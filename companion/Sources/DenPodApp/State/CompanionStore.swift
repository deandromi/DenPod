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
    case history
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
        case .history: return "History"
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
        case .history: return "clock.arrow.circlepath"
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

public enum ScrobbleProviderKind: String, CaseIterable, Identifiable, Sendable {
    case listenBrainz
    case lastFM

    public var id: String { rawValue }

    public var displayName: String {
        switch self {
        case .listenBrainz: return "ListenBrainz"
        case .lastFM: return "Last.fm"
        }
    }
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

    public var convertAllToAAC320: Bool = false {
        didSet {
            if oldValue != convertAllToAAC320 { recomputePlan() }
        }
    }
    public var showFormatAndBitrate: Bool = true
    public var smartShuffling: Bool = false
    public var scrobblingEnabled: Bool = false
    public var backlightTimeoutSeconds: Int = 15
    public var backlightBrightness: DeviceSettings.BacklightBrightness = .medium
    public var sleepTimerMinutes: Int = 0
    public var volumeLimitEnabled: Bool = false
    public var equalizerPreset: String = "Off"
    public var repeatMode: DeviceSettings.RepeatMode = .off
    public var replayGainMode: DeviceSettings.ReplayGainMode = .off
    public var albumViewList: Bool = false
    public var eqCustomActive: Bool = false
    public var eqCustomBands: [Int8] = [0, 0, 0, 0, 0]
    public var metadataLookupEnabled: Bool = false

    // MARK: - playlists, podcasts and Service Mode

    public var playlists: [DenPodPlaylist] = []
    public var podcastFeeds: [PodcastFeed] = []
    public var scrobbleProvider: ScrobbleProviderKind = .listenBrainz
    public var listenBrainzToken: String = ""
    public var lastFMAPIKey: String = ""
    public var lastFMSessionKey: String = ""
    public var lastFMAPISecret: String = ""
    public private(set) var pendingScrobbleCount: Int = 0
    public private(set) var lastScrobbledSequence: UInt32 = 0
    public private(set) var importedScrobbles: [ScrobbleEntry] = []
    /// The aggregated listening history the History section shows (§2.7):
    /// ring plays, imported plays and last positions, merged without
    /// double-counting by `ListeningHistory.build`. Rebuilt whenever the
    /// sources change (state-log import, device refresh, scrobble flush);
    /// it is a view of imported data, never a second library (§7.3).
    public private(set) var listeningHistory: ListeningHistorySummary = .empty
    public private(set) var lastStateLogFailure: StateLogFailure?
    public var fetchedCovers: [ContentHash: Data] = [:]
    public private(set) var downloadingEpisodeIDs: Set<String> = []
    public private(set) var serviceModeStatus: ServiceModeStatus?
    /// Why the last explicit Service Mode query failed, when it did. The
    /// status is then unknown (`serviceModeStatus == nil`) rather than a
    /// fabricated "read-only, can unlock".
    public private(set) var serviceModeStatusError: String?
    public private(set) var serviceModeAwaitingConfirm: Bool = false
    public private(set) var settingsAndPlaylistsDirty: Bool = false
    public let editorialCache = EditorialCacheStore()
    public private(set) var activeManifest: UpdateManifest?

    /// Where §7.8's startup check looks for a release when the environment does
    /// not point somewhere else: the preview manifest published with the
    /// project's GitHub releases.
    public static let defaultUpdateFeedURL =
        "https://github.com/deandromi/DenPod/releases/download/preview/denpod-update-manifest"

    public var updateFeedURL: String =
        ProcessInfo.processInfo.environment["DENPOD_UPDATE_URL"]
        ?? CompanionStore.defaultUpdateFeedURL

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

    /// What normalising the staged tracks' lyrics had to give up — lines
    /// dropped past the device's caps, long lines shortened, a source with
    /// no timed line to show — each tied to its track and `.lrc` path. The
    /// lyrics that reach the device are already inside its caps; this list
    /// is how the person is told what changed on the way, so a missing verse
    /// is never a silent truncation (§7.7).
    public private(set) var lyricsWarnings: [LyricsWarningRecord] = []

    /// True after a cable was pulled (or a sync stopped) while work was pending.
    public private(set) var interruptedResumeAvailable: Bool = false

    public private(set) var availableUpdate: UpdateDecision?
    public private(set) var statusMessage: String?

    /// Where the startup check's release description comes from.
    ///
    /// nil in the app: `checkForUpdates()` then reads `updateFeedURL` (§3.10's
    /// feed) and falls back to the manifest installed beside the app. The suite
    /// sets it so §7.8's flows are decided from a release it wrote, rather than
    /// from whatever this machine happens to have installed.
    @ObservationIgnored
    public var releaseManifestProvider: (@Sendable () async -> UpdateManifest?)? = nil

    // MARK: - private state

    /// The Mac file behind each staged content hash. This is the only place a
    /// track's bytes can be found; the device path is placed, not a Mac path.
    @ObservationIgnored private var stagedFiles: [ContentHash: URL] = [:]

    /// Each staged track's normalised lyrics, prepared when the file was
    /// added (sidecar first, then its embedded tag). The planner turns an
    /// entry with a supply into a `.lrc` line beside the track's audio line;
    /// an entry without one is a warning in `lyricsWarnings`, kept so the
    /// reason travels with the track.
    @ObservationIgnored private var stagedLyrics: [ContentHash: LyricsPreparation] = [:]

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
    @ObservationIgnored private let serviceModeTransport: any ServiceModeTransport
    @ObservationIgnored private let secretStore: any SecretStore
    @ObservationIgnored private var settingsUpdatedUnixSeconds: UInt64 = 0

    /// The last state-log snapshot imported this session, and the index
    /// records its hashes were joined against. Retained so the history
    /// summary can be rebuilt after a flush or a device refresh without
    /// re-reading the state image; session memory only, like the staged
    /// library (§7.3).
    @ObservationIgnored private var lastStateLogSnapshot: StateLogSnapshot?
    @ObservationIgnored private var lastHistoryIndexTracks: [DenPodIndexTrack] = []

    public init(monitor: DeviceMonitor = DeviceMonitor(),
                serviceModeTransport: (any ServiceModeTransport)? = nil,
                secretStore: any SecretStore = KeychainSecretStore()) {
        self.monitor = monitor
        self.secretStore = secretStore
        self.serviceModeTransport = serviceModeTransport ?? HelperServiceModeTransport {
            monitor.connectedDevice?.bsdDisk
                ?? monitor.attachedDevice?.bsdDisks.first.map(DeviceSignature.rootDisk)
        }
        self.listenBrainzToken = secretStore.read(account: "listenbrainz.token") ?? ""
        self.lastFMAPIKey = secretStore.read(account: "lastfm.apiKey") ?? ""
        self.lastFMSessionKey = secretStore.read(account: "lastfm.sessionKey") ?? ""
        self.lastFMAPISecret = secretStore.read(account: "lastfm.apiSecret") ?? ""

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

    public var simulatorStagedFiles: [ContentHash: URL] {
        stagedFiles
    }

    public func cacheFetchedCover(_ data: Data,
                                  for tracks: [Track],
                                  cacheKey: String) throws {
        try editorialCache.saveCoverData(data, forKey: cacheKey)
        for track in tracks {
            fetchedCovers[track.contentHash] = data
        }
    }

    public var serviceRefusalCode: UInt16? {
        guard let code = serviceModeStatus?.refusalCode, code != 0 else { return nil }
        return code
    }

    public var deviceSettings: DeviceSettings {
        let accentIdx = UInt8(DenPodAccent.allCases.firstIndex(of: accent) ?? 0)
        return DeviceSettings(
            accentIndex: accentIdx,
            backlight: DeviceSettings.BacklightTimeout(seconds: backlightTimeoutSeconds),
            brightness: backlightBrightness,
            shuffle: smartShuffling,
            repeatMode: repeatMode,
            volumeLimit: volumeLimitEnabled,
            eqPreset: DeviceSettings.EQPreset(displayName: equalizerPreset),
            volume255: 200,
            albumViewList: albumViewList,
            showFormat: showFormatAndBitrate,
            replayGain: replayGainMode,
            eqCustomActive: eqCustomActive,
            eqCustomDB: eqCustomBands,
            updatedUnixSeconds: settingsUpdatedUnixSeconds,
            sleepTimerMinutes: sleepTimerMinutes
        )
    }

    public func markSettingsChanged() {
        settingsUpdatedUnixSeconds = UInt64(Date().timeIntervalSince1970)
        settingsAndPlaylistsDirty = true
    }

    public func applyDeviceSettings(_ settings: DeviceSettings) {
        let index = Int(settings.accentIndex)
        if DenPodAccent.allCases.indices.contains(index) {
            accent = DenPodAccent.allCases[index]
        }
        backlightTimeoutSeconds = settings.backlight.seconds
        backlightBrightness = settings.brightness
        smartShuffling = settings.shuffle
        repeatMode = settings.repeatMode
        volumeLimitEnabled = settings.volumeLimit
        equalizerPreset = settings.eqPreset.displayName
        albumViewList = settings.albumViewList
        showFormatAndBitrate = settings.showFormat
        replayGainMode = settings.replayGain
        eqCustomActive = settings.eqCustomActive
        eqCustomBands = DeviceSettings.clampedEQBands(settings.eqCustomDB)
        sleepTimerMinutes = settings.sleepTimerMinutes
        settingsUpdatedUnixSeconds = settings.updatedUnixSeconds
        settingsAndPlaylistsDirty = false
    }

    public func setEQBand(_ index: Int, decibels: Int8) {
        guard (0..<DeviceSettings.eqBandCount).contains(index) else { return }
        var updated = DeviceSettings.clampedEQBands(eqCustomBands)
        updated[index] = min(max(decibels, DeviceSettings.eqMinDB), DeviceSettings.eqMaxDB)
        eqCustomBands = updated
        eqCustomActive = true
        markSettingsChanged()
    }

    public func resetCustomEQ() {
        eqCustomBands = [0, 0, 0, 0, 0]
        eqCustomActive = false
        markSettingsChanged()
    }

    public func addPlaylist(name: String, trackPaths: [String] = []) {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty,
              let sanitized = try? PlaylistCodec.sanitizeName(trimmed),
              !playlists.contains(where: { $0.name.caseInsensitiveCompare(sanitized) == .orderedSame }) else {
            return
        }
        let cleaned = trackPaths.compactMap { try? PlaylistCodec.normalizeTrackPath($0) }
        playlists.append(DenPodPlaylist(name: sanitized, trackPaths: cleaned))
        playlists.sort {
            $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending
        }
        settingsAndPlaylistsDirty = true
    }

    public func addTrack(_ path: String, toPlaylist named: String) {
        guard let normalizedPath = try? PlaylistCodec.normalizeTrackPath(path),
              let index = playlists.firstIndex(where: { $0.name == named }) else {
            return
        }
        if !playlists[index].trackPaths.contains(normalizedPath) {
            playlists[index].trackPaths.append(normalizedPath)
            settingsAndPlaylistsDirty = true
        }
    }

    public func deletePlaylist(id: String) {
        let before = playlists.count
        playlists.removeAll { $0.id == id }
        if playlists.count != before {
            settingsAndPlaylistsDirty = true
        }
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

    public func requestServiceWriteUnlock() async {
        guard isServiceMode else { return }
        serviceModeAwaitingConfirm = true
        do {
            let status = try await serviceModeTransport.requestWriteUnlock()
            serviceModeStatus = status
            serviceModeStatusError = nil
            serviceModeAwaitingConfirm = status.isReadOnly
            statusMessage = status.isReadOnly
                ? "Hold Centre on the DenPod to confirm write unlock."
                : "Write access unlocked for this repair session."
        } catch let error as ServiceModeError where error == .hardwareConfirmationPending {
            statusMessage = error.errorDescription
        } catch {
            serviceModeAwaitingConfirm = false
            statusMessage = error.localizedDescription
        }
    }

    public func relockServiceMode() async {
        guard isServiceMode else { return }
        do {
            let status = try await serviceModeTransport.relock()
            serviceModeStatus = status
            serviceModeAwaitingConfirm = false
            statusMessage = "DenPod returned to read-only Service Mode."
        } catch {
            statusMessage = error.localizedDescription
        }
    }

    public func saveScrobbleCredentials() {
        do {
            if listenBrainzToken.isEmpty {
                try secretStore.delete(account: "listenbrainz.token")
            } else {
                try secretStore.write(listenBrainzToken, account: "listenbrainz.token")
            }
            if lastFMAPIKey.isEmpty {
                try secretStore.delete(account: "lastfm.apiKey")
            } else {
                try secretStore.write(lastFMAPIKey, account: "lastfm.apiKey")
            }
            if lastFMSessionKey.isEmpty {
                try secretStore.delete(account: "lastfm.sessionKey")
            } else {
                try secretStore.write(lastFMSessionKey, account: "lastfm.sessionKey")
            }
            if lastFMAPISecret.isEmpty {
                try secretStore.delete(account: "lastfm.apiSecret")
            } else {
                try secretStore.write(lastFMAPISecret, account: "lastfm.apiSecret")
            }
            statusMessage = "Scrobble credentials saved to Keychain."
        } catch {
            statusMessage = error.localizedDescription
        }
    }

    @discardableResult
    public func flushPendingScrobbles(
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) async -> Int {
        guard scrobblingEnabled else { return 0 }
        let mountURL = monitor.connectedDevice?.mountURL

        var mountedEntries: [ScrobbleEntry] = []
        if let mountURL {
            do {
                mountedEntries = try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.read(from: mountURL)
                }.value
            } catch {
                statusMessage = "Could not read device scrobble history: \(error.localizedDescription)"
                return 0
            }
        }

        let entries = mountedEntries + importedScrobbles
        pendingScrobbleCount = entries.count
        guard !entries.isEmpty else { return 0 }

        let service: ScrobbleService
        switch scrobbleProvider {
        case .listenBrainz:
            guard !listenBrainzToken.isEmpty else {
                statusMessage = "Enter a ListenBrainz user token to flush scrobbles."
                return 0
            }
            service = .listenBrainz(token: listenBrainzToken)
        case .lastFM:
            guard !lastFMAPIKey.isEmpty, !lastFMSessionKey.isEmpty, !lastFMAPISecret.isEmpty else {
                statusMessage = "Enter Last.fm credentials to flush scrobbles."
                return 0
            }
            service = .lastFM(apiKey: lastFMAPIKey,
                              sessionKey: lastFMSessionKey,
                              apiSecret: lastFMAPISecret)
        }

        let client = ScrobbleClient(isEnabled: true, service: service, transport: transport)
        for entry in entries {
            client.enqueue(entry)
        }

        do {
            let sent = try await client.flushPending()
            if let mountURL {
                try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.clear(at: mountURL)
                }.value
            }
            importedScrobbles.removeAll()
            pendingScrobbleCount = 0
            // The stored plays are gone (sent, by the person's own opt-in);
            // the ring plays this session imported remain the record.
            rebuildListeningHistory(storedEntries: [])
            statusMessage = "Scrobbled \(sent) play" + (sent == 1 ? "." : "s.")
            return sent
        } catch {
            statusMessage = "Scrobble failed: \(error.localizedDescription)"
            return 0
        }
    }

    public func importStateLogScrobbles(from stateImageURL: URL) async -> String {
        let snapshot: StateLogSnapshot
        do {
            snapshot = try await Task.detached(priority: .utility) {
                try StateLogReader.read(from: stateImageURL)
            }.value
        } catch {
            let message = "Could not read 0xDF state log: \(error.localizedDescription)"
            statusMessage = message
            return message
        }

        lastStateLogFailure = snapshot.lastFailure
        lastStateLogSnapshot = snapshot

        var tracks: [DenPodIndexTrack] = []
        if let mountURL = monitor.connectedDevice?.mountURL {
            let indexURL = mountURL.appendingPathComponent(DenPodIndexWriter.fileName)
            let mountedTracks = await Task.detached(priority: .utility) {
                (try? DenPodIndexWriter.readTracks(at: indexURL)) ?? []
            }.value
            tracks.append(contentsOf: mountedTracks)
        }

        var seenLowHashes = Set(tracks.map(\.contentHashLow))
        for track in stagedTracks {
            guard let file = stagedFiles[track.contentHash] else {
                continue
            }
            let facts = await AudioInspection.indexFacts(for: file)
            let record = DenPodIndexTrack(
                contentHash: track.contentHash,
                path: track.path,
                artist: facts.artist,
                album: facts.album,
                title: facts.title,
                lengthBytes: track.bytes,
                durationMilliseconds: facts.durationMilliseconds,
                track: facts.track,
                disc: facts.disc,
                year: facts.year,
                format: track.format
            )
            if seenLowHashes.insert(record.contentHashLow).inserted {
                tracks.append(record)
            }
        }

        lastHistoryIndexTracks = tracks

        // A relaunch starts with the watermark at 0; continue from what the
        // volume already records, or the same ring is imported all over
        // again (Oscar bug 3).
        if let mountURL = monitor.connectedDevice?.mountURL {
            let stored = (try? ScrobbleHistoryStore.read(from: mountURL)) ?? []
            loadScrobbleWatermark(from: mountURL, storedEntries: stored)
        }

        let imported = StateLogReader.scrobbleEntries(
            from: snapshot,
            indexTracks: tracks,
            afterSequence: lastScrobbledSequence
        )
        if imported.maxSequence > lastScrobbledSequence {
            lastScrobbledSequence = imported.maxSequence
        }

        if !imported.entries.isEmpty {
            var storedEverywhere = true
            if let mountURL = monitor.connectedDevice?.mountURL {
                do {
                    try await Task.detached(priority: .utility) {
                        for entry in imported.entries {
                            try ScrobbleHistoryStore.append(entry, to: mountURL)
                        }
                    }.value
                    let mountedCount = (try? ScrobbleHistoryStore.read(from: mountURL).count) ?? 0
                    pendingScrobbleCount = mountedCount + importedScrobbles.count
                } catch {
                    storedEverywhere = false
                    importedScrobbles.append(contentsOf: imported.entries)
                    pendingScrobbleCount += imported.entries.count
                }
            } else {
                storedEverywhere = false
                importedScrobbles.append(contentsOf: imported.entries)
                pendingScrobbleCount = importedScrobbles.count
            }

            // Only persist once every new play is stored: a failed append
            // must be retried next launch, and the sequence each stored
            // entry carries keeps the retry from appending what did land.
            if storedEverywhere {
                persistScrobbleWatermarkIfMounted()
            }

            rebuildListeningHistory(
                storedEntries: await storedScrobbleEntriesForHistory())

            let count = imported.entries.count
            let message = "Imported \(count) scrobble" + (count == 1 ? "" : "s")
                + " from 0xDF bank \(snapshot.activeBank) (seq \(imported.maxSequence))."
            statusMessage = message
            return message
        }

        // Nothing new to import, but the snapshot's ring and resumes are
        // still history worth showing (e.g. after a flush cleared the
        // stored entries, or a state image is re-imported). The watermark
        // may still have advanced past records that were skipped (spoken,
        // or no index match); persisting it stops them being replayed.
        persistScrobbleWatermarkIfMounted()
        rebuildListeningHistory(
            storedEntries: await storedScrobbleEntriesForHistory())

        let message: String
        if snapshot.scrobbles.isEmpty {
            message = "Read 0xDF bank \(snapshot.activeBank): no scrobble records found."
        } else {
            message = "Read 0xDF bank \(snapshot.activeBank): \(snapshot.scrobbles.count) scrobble"
                + (snapshot.scrobbles.count == 1 ? "" : "s")
                + " (seq \(imported.maxSequence)), 0 new matched tracks."
        }
        statusMessage = message
        return message
    }

    /// Stored plays as the history merge sees them: the mounted
    /// `.denpod/scrobbles.json` entries plus any session imports that never
    /// reached the volume — the same sum `pendingScrobbleCount` reports.
    private func storedScrobbleEntriesForHistory() async -> [ScrobbleEntry] {
        guard let mountURL = monitor.connectedDevice?.mountURL else {
            return importedScrobbles
        }
        let mounted = await Task.detached(priority: .utility) {
            (try? ScrobbleHistoryStore.read(from: mountURL)) ?? []
        }.value
        return mounted + importedScrobbles
    }

    /// Continue the import watermark from what the volume records: the
    /// persisted watermark and the sequences of the plays stored beside it.
    /// The session value only ever rises, so an import this session that
    /// already advanced does not go backwards.
    private func loadScrobbleWatermark(from mountURL: URL,
                                       storedEntries: [ScrobbleEntry]) {
        let recorded = ScrobbleHistoryStore.readWatermark(
            from: mountURL, storedEntries: storedEntries)
        if recorded > lastScrobbledSequence {
            lastScrobbledSequence = recorded
        }
    }

    /// Save the watermark next to `scrobbles.json`, when a volume is mounted
    /// to save it on. A failed write is not fatal: the stored entries carry
    /// their sequences, so the next import still recognises them.
    private func persistScrobbleWatermarkIfMounted() {
        guard lastScrobbledSequence > 0,
              let mountURL = monitor.connectedDevice?.mountURL else { return }
        try? ScrobbleHistoryStore.writeWatermark(lastScrobbledSequence, to: mountURL)
    }

    /// Rebuild `listeningHistory` from the retained snapshot (if any), the
    /// index records it was joined against, and the stored plays. The merge
    /// rule itself — no play counted twice — lives in
    /// `ListeningHistory.build`; this only gathers its inputs.
    private func rebuildListeningHistory(storedEntries: [ScrobbleEntry]) {
        listeningHistory = ListeningHistory.build(
            snapshot: lastStateLogSnapshot,
            indexTracks: lastHistoryIndexTracks,
            storedEntries: storedEntries,
            importedThroughSequence: lastScrobbledSequence)
    }

    public func downloadAndStagePodcastEpisode(
        _ episode: PodcastEpisode,
        client: PodcastFeedClient = PodcastFeedClient()
    ) async {
        guard !downloadingEpisodeIDs.contains(episode.id) else { return }
        downloadingEpisodeIDs.insert(episode.id)
        defer { downloadingEpisodeIDs.remove(episode.id) }

        let rawExt = episode.enclosureURL.pathExtension
        let ext = rawExt.isEmpty ? "mp3" : rawExt
        let safeStem = episode.title
            .map { $0.isLetter || $0.isNumber || $0 == "-" || $0 == " " ? $0 : "_" }
            .reduce("") { $0 + String($1) }
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let fileName = (safeStem.isEmpty ? "episode" : safeStem) + ".\(ext)"

        let stagingDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod-Podcasts", isDirectory: true)
        let dest = stagingDir.appendingPathComponent(fileName)

        do {
            _ = try await client.downloadEpisode(episode, to: dest)
            await addFiles(urls: [dest], kind: .podcasts)
        } catch {
            statusMessage = "Podcast download failed: \(error.localizedDescription)"
        }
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
            if monitor.attachedDevice != nil {
                statusMessage = attachedDeviceGuidance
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
            serviceModeStatus = nil
            serviceModeStatusError = nil
            serviceModeAwaitingConfirm = false
            pendingScrobbleCount = importedScrobbles.count
            rebuildListeningHistory(storedEntries: importedScrobbles)
            return false
        }

        let snapshot = await monitor.readDeviceSnapshot(from: device)
        guard monitor.connectedDevice?.id == device.id else { return false }

        // The raw bytes at each path, kept before the identity correction: the
        // executor verifies a move or a removal against what is on the disk.
        deviceFileHashByPath = Dictionary(
            snapshot.entries.map { ($0.path, $0.sourceHash) }
                + snapshot.lyricsEntries.map { ($0.path, $0.sourceHash) },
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
                                        freeBytes: snapshot.freeBytes,
                                        lyricsEntries: snapshot.lyricsEntries)
        if !settingsAndPlaylistsDirty {
            let loadedState = await Task.detached(priority: .utility) {
                let settings = try? DeviceSettingsStore.read(from: device.mountURL)
                let lists = (try? PlaylistDirectory.readAll(from: device.mountURL)) ?? []
                let scrobbleEntries = (try? ScrobbleHistoryStore.read(from: device.mountURL)) ?? []
                return (settings, lists, scrobbleEntries)
            }.value
            if let settings = loadedState.0 {
                applyDeviceSettings(settings)
            }
            playlists = loadedState.1
            loadScrobbleWatermark(from: device.mountURL,
                                  storedEntries: loadedState.2)
            pendingScrobbleCount = loadedState.2.count + importedScrobbles.count
            rebuildListeningHistory(
                storedEntries: loadedState.2 + importedScrobbles)
        } else {
            let mountedEntries = await Task.detached(priority: .utility) {
                (try? ScrobbleHistoryStore.read(from: device.mountURL)) ?? []
            }.value
            loadScrobbleWatermark(from: device.mountURL,
                                  storedEntries: mountedEntries)
            pendingScrobbleCount = mountedEntries.count + importedScrobbles.count
            rebuildListeningHistory(
                storedEntries: mountedEntries + importedScrobbles)
        }
        recomputePlan()
        // Service Mode status is NOT polled here: it elevates through
        // `osascript`, so it is queried only on explicit user action in
        // the Service Mode UI (`refreshServiceModeStatus()`).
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
                                       hash: facts.hash,
                                       format: facts.format)
            let track = Track(contentHash: facts.hash,
                              path: path,
                              bytes: facts.bytes,
                              format: facts.format,
                              sampleRate: facts.sampleRate,
                              bitDepth: facts.bitDepth,
                              kind: kind)
            stagedTracks.append(track)
            stagedFiles[facts.hash] = url
            if let preparation = prepareLyrics(for: url) {
                stagedLyrics[facts.hash] = preparation
            }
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

    /// A track's lyrics, prepared for the plan: the person's sidecar beside
    /// the file first, then the file's own embedded tag — the same order
    /// §7.5 gives a person's cover over a file's. A sidecar that holds
    /// nothing timed is the authority even so: its warning says why nothing
    /// was sent, which falling back to the tag would hide. Both sources are
    /// local files the person already owns; nothing is fetched (§3.10).
    ///
    /// The normalisation itself is `DenPodLyrics`' — this is only the
    /// finding. It runs here, when the file is added, so the warnings are
    /// the store's from the first plan on.
    private func prepareLyrics(for url: URL) -> LyricsPreparation? {
        if let sidecar = DenPodLyrics.sidecarURL(forAudioURL: url),
           let data = try? Data(contentsOf: sidecar) {
            return DenPodLyrics.prepare(data: data)
        }
        if let embedded = DenPodLyrics.embeddedLyrics(at: url) {
            return DenPodLyrics.prepare(text: embedded)
        }
        return nil
    }

    /// Remove one staged track by the only identity it has (§7.7).
    public func removeStagedTrack(id: ContentHash) {
        guard !isSyncing else {
            statusMessage = "Wait for the current sync to finish."
            return
        }

        stagedTracks.removeAll { $0.contentHash == id }
        stagedFiles.removeValue(forKey: id)
        stagedLyrics.removeValue(forKey: id)
        if selectedTrackID == id.hex {
            selectedTrackID = nil
        }
        recomputePlan()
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
            lyricsByTrack: stagedLyrics.compactMapValues(\.supply))
        currentPlan = verified(planned)
        refreshLyricsWarnings(plan: planned)
    }

    /// The warnings a person can read, from the plan when there is one (it
    /// carries every supplied track's) and from the staged preparations when
    /// there is not — no device connected yet is no reason to hide that a
    /// sidecar was over the device's caps.
    private func refreshLyricsWarnings(plan: SyncPlan?) {
        // The plan carries every supplied track's warnings. A track whose
        // lyrics prepared to nothing — no timed line to show — has no supply
        // for the planner to see, so its warning is added from the staged
        // preparation here: "nothing was sent" must be said by someone.
        var records = plan?.lyricsWarnings ?? []
        for track in stagedTracks {
            guard let preparation = stagedLyrics[track.contentHash] else { continue }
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
                        refusals: plan.refusals,
                        lyricsWarnings: plan.lyricsWarnings)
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
        if isServiceMode && serviceModeReadOnly {
            statusMessage = "DenPod is in read-only Service Mode. Unlock write access first."
            return
        }
        guard let plan = currentPlan else {
            statusMessage = "Nothing is waiting."
            return
        }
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
                statusMessage = "Nothing is waiting."
                return
            }

            var failures: [String] = []
            if settingsAndPlaylistsDirty {
                let note = await writeSettingsAndPlaylists(to: device.mountURL)
                if !note.isEmpty { failures.append(note) }
            }
            let indexResult = await writeDeviceIndexChecked()
            if !indexResult.ok { failures.append(indexResult.note) }

            if failures.isEmpty {
                statusMessage = (settingsAndPlaylistsDirty
                    ? "Settings and playlists synced."
                    : "Device index written.") + indexResult.note
            } else {
                statusMessage = "Sync failed:" + failures.joined()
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
            guard let file = stagedFiles[track.contentHash] else { continue }
            copies[track.contentHash] = SyncUpload(file: file,
                                                   hash: track.contentHash)
            sources[track.contentHash] = TranscodeSource(file: file,
                                                         track: track)
            if let supply = stagedLyrics[track.contentHash]?.supply,
               copies[supply.contentHash] == nil {
                let lyricsFile = workspace.appendingPathComponent(
                    "lyrics-\(supply.contentHash.hex).lrc")
                try? supply.normalizedData.write(to: lyricsFile)
                copies[supply.contentHash] = SyncUpload(
                    file: lyricsFile, hash: supply.contentHash)
            }
        }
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

        // §9.9's index describes the same device the read just measured, so it
        // is written after that read and before the run is called finished —
        // including after an interrupted run, so whatever tracks landed get
        // a consistent index instead of booting E-09. A failure to write it
        // fails the run below; it is never folded into a success note.
        let indexResult = await writeDeviceIndexChecked()
        let indexNote = indexResult.note
        let configNote = interrupted ? "" : await writeSettingsAndPlaylists(to: device.mountURL)
        var scrobbleNote = ""
        if !interrupted && scrobblingEnabled && pendingScrobbleCount > 0 {
            let sent = await flushPendingScrobbles()
            if sent > 0 {
                scrobbleNote = " \(sent) scrobble" + (sent == 1 ? "" : "s") + " sent."
            }
        }
        let extraNotes = indexNote + configNote + scrobbleNote

        isSyncing = false

        if interrupted {
            interruptedResumeAvailable = monitor.connectedDevice == nil
                || pendingCount > 0
            statusMessage = interruptedResumeAvailable
                ? "Sync interrupted. Reconnect the DenPod to continue." + extraNotes
                : "Sync complete." + extraNotes
        } else if !indexResult.ok {
            // The tracks landed (or not) but the index did not: the run is a
            // failure, however the transfers went, because the device boots
            // from that file (§9.9).
            statusMessage = "Sync failed." + indexResult.note + configNote + scrobbleNote
        } else if !lastFailures.isEmpty {
            statusMessage = (lastFailures.count == 1
                ? "1 file could not be transferred."
                : "\(lastFailures.count) files could not be transferred.")
                + extraNotes
        } else {
            syncProgress = 1
            interruptedWhileSyncing = false
            interruptedResumeAvailable = false
            statusMessage = "Sync complete." + extraNotes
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
            // Nothing is waiting, but this is the point §9.9's file is allowed
            // to catch up: the device was just read, and a volume that has never
            // had an index (or one written by an older build) gets the current
            // record from the same read.
            let indexResult = await writeDeviceIndexChecked()
            statusMessage = indexResult.ok
                ? "Everything is already on the device." + indexResult.note
                : "Sync failed." + indexResult.note
            return
        }
        await startSync()
    }

    // MARK: - §9.9's index

    /// Write `denpod-index` at the root of the music volume, from what the
    /// device holds now.
    ///
    /// The records are the device's files (`deviceSnapshot`), not the staged
    /// list: a track someone put on the volume by hand is part of the library
    /// too, and §7.3 forbids the window keeping a second one. A file this
    /// session wrote takes its metadata from the Mac source that produced it; a
    /// file from an earlier session keeps the record the previous index held;
    /// anything else is an ordinary `Unknown//Unsorted` record, which §9.9 says
    /// is exactly what the flag is for.
    ///
    /// Write an empty valid `/denpod-index` (when absent) and a real
    /// `.denpod/device.json` on a mounted volume. The prepare sheet and the
    /// install wizard call this once the volume is mounted, so a freshly
    /// prepared device never boots to E-09 over a missing index.
    public func writeDeviceBootstrapFiles(at mountURL: URL,
                                          deviceName: String,
                                          version: String?,
                                          bootloader: String?,
                                          boardID: UInt32?) throws {
        try DeviceBootstrap.writeBootstrapFiles(at: mountURL,
                                                deviceName: deviceName,
                                                version: version,
                                                bootloader: bootloader,
                                                boardID: boardID)
    }

    /// The format's own sentence for `statusMessage`, for callers that only
    /// report. Sync paths use `writeDeviceIndexChecked()` so a failure
    /// fails the run instead of riding along as a note.
    private func writeDeviceIndex() async -> String {
        await writeDeviceIndexChecked().note
    }

    /// Write the index and `device.json`, reporting success separately from
    /// the sentence: a failed index write is a failed sync (§9.9), never a
    /// "Sync complete" with a footnote.
    private func writeDeviceIndexChecked() async -> (note: String, ok: Bool) {
        guard let device = monitor.connectedDevice else {
            return (" The device index could not be written: the DenPod is "
                + "not connected.", false)
        }
        let indexURL = device.mountURL
            .appendingPathComponent(DenPodIndexWriter.fileName)

        let previous = (try? DenPodIndexWriter.readTracks(at: indexURL)) ?? []
        var previousByPath: [String: DenPodIndexTrack] = [:]
        for record in previous {
            previousByPath[record.path] = record
        }

        var stagedByPath: [String: Track] = [:]
        for track in stagedTracks {
            stagedByPath[track.path] = track
        }

        var records: [DenPodIndexTrack] = []
        var covers: [(hash64: UInt64, source: URL?, fallbackData: Data?)] = []
        records.reserveCapacity(deviceSnapshot.entries.count)

        for entry in deviceSnapshot.entries {
            if let track = stagedByPath[entry.path] {
                let record = await indexTrack(for: track, entry: entry,
                                              mountURL: device.mountURL)
                records.append(record)
                // §9.10's covers are named by the record's own hash, so the
                // cover written is the one the device will look up from the
                // record it was just given.
                let source = stagedFiles[track.contentHash]
                let fallbackData = fetchedCovers[track.contentHash]
                if source != nil || fallbackData != nil {
                    covers.append((record.contentHashLow, source, fallbackData))
                }
            } else if let kept = previousByPath[entry.path] {
                records.append(kept)
            } else {
                records.append(unknownIndexTrack(for: entry,
                                                mountURL: device.mountURL))
            }
        }

        do {
            let summary = try await Task.detached(priority: .utility) {
                try DenPodIndexWriter.write(records, to: indexURL)
            }.value
            let coverNote = await writeCovers(covers, to: device.mountURL)
            // `.denpod/device.json` is rewritten from what is known for
            // real — the manifest's board and versions when a release is
            // active, else the connected device's own report — so the
            // volume stops reporting board 0x00000000. Fields the new
            // record does not know are preserved by the merge.
            try writeDeviceJSON(for: device)
            return (" Index written: \(summary.records) record"
                + (summary.records == 1 ? "" : "s")
                + ", \(summary.bytes) bytes." + coverNote, true)
        } catch {
            return (" The device index could not be written: "
                + error.localizedDescription, false)
        }
    }

    /// Write `.denpod/device.json` for the connected device. The board is
    /// the verified manifest's when one is active (a real board such as
    /// `0x36470001`, never the `0` a missing file used to report), else the
    /// device's own reported board.
    private func writeDeviceJSON(for device: ConnectedDevice) throws {
        let manifest = activeManifest
        let versionText = manifest?.firmware.version.numberText
            ?? nonzeroVersionText(device.version)
        let bootloaderText = manifest?.bootloader.version.numberText
            ?? nonzeroVersionText(device.bootloaderVersion)
        let boardID: UInt32? = {
            if let manifestBoard = manifest?.boardID, manifestBoard != 0 {
                return manifestBoard
            }
            return device.boardID != 0 ? device.boardID : nil
        }()
        try DeviceBootstrap.writeDeviceJSON(at: device.mountURL,
                                            deviceName: device.name,
                                            version: versionText,
                                            bootloader: bootloaderText,
                                            boardID: boardID)
    }

    /// Write `device.json` on the connected device (firmware flash and
    /// prepare paths call this once the volume is mounted again).
    public func writeDeviceJSONToConnectedDevice() {
        guard let device = monitor.connectedDevice else { return }
        try? writeDeviceJSON(for: device)
    }

    private func nonzeroVersionText(_ version: DenPodVersion) -> String? {
        guard version.major != 0 || version.minor != 0 || version.patch != 0 else {
            return nil
        }
        return version.numberText
    }

    private func writeSettingsAndPlaylists(to mountURL: URL) async -> String {
        let settingsToWrite = deviceSettings
        let playlistsToSync = playlists
        let errorNote: String? = await Task.detached(priority: .utility) {
            do {
                try DeviceSettingsStore.write(settingsToWrite, to: mountURL)
                try PlaylistDirectory.sync(playlistsToSync, to: mountURL)
                return nil
            } catch {
                return " " + error.localizedDescription
            }
        }.value
        if let errorNote {
            return errorNote
        }
        settingsAndPlaylistsDirty = false
        return ""
    }

    /// §9.10's covers: one `Covers/<hash>.rgb68` and one `.rgb112` per record
    /// whose Mac source this session still holds, written after the index
    /// because the file name is the record's own `content_hash`.
    ///
    /// The art is the file's own, or a `cover.jpg`/`cover.png`/`folder.jpg`
    /// beside it — §7.5's order, with no database consulted. A track with no art
    /// is skipped, because a missing cover is not a failure; a cover that cannot
    /// be written is reported in the run's message rather than hidden behind
    /// "Sync complete".
    private func writeCovers(_ covers: [(hash64: UInt64, source: URL?, fallbackData: Data?)],
                             to mountURL: URL) async -> String {
        guard !covers.isEmpty else { return "" }
        return await Task.detached(priority: .utility) {
            var written = 0
            var failed = 0
            for cover in covers {
                // §7.5 priority: file's own embedded art or folder art first,
                // then opt-in cached cover art fetched by user request.
                var art: Data? = nil
                if let source = cover.source {
                    art = await CoverArt.imageData(for: source)
                }
                if art == nil {
                    art = cover.fallbackData
                }
                guard let art else {
                    continue
                }
                guard let images = DenPodCoverWriter.coverData(from: art) else {
                    failed += 1
                    continue
                }
                do {
                    try DenPodCoverWriter.write(images, hash64: cover.hash64,
                                               to: mountURL)
                    written += 1
                } catch {
                    failed += 1
                }
            }
            guard written > 0 || failed > 0 else { return "" }
            var note = written > 0
                ? " \(written) cover" + (written == 1 ? "" : "s") + " written."
                : ""
            if failed > 0 {
                note += " \(failed) cover"
                    + (failed == 1 ? "" : "s") + " could not be written."
            }
            return note
        }.value
    }

    /// One staged file's record, with the metadata its Mac source carries.
    ///
    /// The format comes from the device path's extension rather than the
    /// source's: a file reduced or converted at sync is on the device in a
    /// different container than the Mac file that produced it, and the index
    /// describes the device (§7.7, §11.3).
    private func indexTrack(for track: Track,
                            entry: DeviceEntry,
                            mountURL: URL) async -> DenPodIndexTrack {
        let facts: IndexFacts
        if let file = stagedFiles[track.contentHash] {
            facts = await AudioInspection.indexFacts(for: file)
        } else {
            facts = IndexFacts(title: "", artist: "", album: "",
                               year: 0, track: 0, disc: 0,
                               durationMilliseconds: 0)
        }

        let format = Self.resolvedIndexFormat(for: track, entryPath: entry.path)
        let deviceHash = deviceFileHashByPath[entry.path] ?? track.contentHash

        var bitrate: UInt16 = 0
        if facts.durationMilliseconds > 0 {
            let bitsPerSecond = Double(entry.bytes) * 8 * 1000
                / Double(facts.durationMilliseconds)
            bitrate = UInt16(clamping: Int((bitsPerSecond / 1000).rounded()))
        }

        let seekAnchors: [UInt64]?
        if format == .mp3 {
            let deviceURL = mountURL.appendingPathComponent(entry.path)
            let fallbackURL = stagedFiles[track.contentHash]
            seekAnchors = await Task.detached(priority: .utility) {
                MP3SeekTableBuilder.anchors(at: deviceURL)
                    ?? fallbackURL.flatMap(MP3SeekTableBuilder.anchors(at:))
            }.value
        } else {
            seekAnchors = nil
        }

        return DenPodIndexTrack(contentHash: deviceHash,
                                path: entry.path,
                                artist: facts.artist,
                                album: facts.album,
                                title: facts.title,
                                lengthBytes: entry.bytes,
                                durationMilliseconds: facts.durationMilliseconds,
                                track: facts.track,
                                disc: facts.disc,
                                year: facts.year,
                                format: format,
                                bitrateKilobits: bitrate,
                                seekAnchors: seekAnchors)
    }

    /// A file the companion has no metadata for: §7.5's `Unknown//Unsorted`,
    /// carrying its path, its bytes and its identity, and nothing invented.
    /// The format still comes from the extension, so a file the device can
    /// decode is not flagged unplayable just because its tags are missing.
    private func unknownIndexTrack(for entry: DeviceEntry,
                                   mountURL: URL) -> DenPodIndexTrack {
        let deviceHash = deviceFileHashByPath[entry.path] ?? entry.sourceHash
        let format = AudioInspection.format(
            forExtension: (entry.path as NSString).pathExtension)
        let seekAnchors: [UInt64]? = format == .mp3
            ? MP3SeekTableBuilder.anchors(at: mountURL.appendingPathComponent(entry.path))
            : nil
        return DenPodIndexTrack(contentHash: deviceHash,
                                path: entry.path,
                                lengthBytes: entry.bytes,
                                format: format,
                                seekAnchors: seekAnchors)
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
            activeManifest = nil
            availableUpdate = nil
            statusMessage = "Connect a DenPod to check for updates."
            return
        }

        var fetchedManifest: UpdateManifest? = nil
        let trimmedFeedURL = updateFeedURL.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmedFeedURL.isEmpty,
           let feedURL = URL(string: trimmedFeedURL),
           feedURL.scheme == "https" || feedURL.scheme == "http" {
            fetchedManifest = try? await UpdateFeedClient().fetchManifest(from: feedURL)
        }

        let manifest: UpdateManifest
        if let fetchedManifest {
            manifest = fetchedManifest
        } else if let provider = releaseManifestProvider,
                  let provided = await provider() {
            manifest = provided
        } else {
            manifest = await Task.detached(priority: .utility) {
                ReleaseFeed.load()
            }.value ?? ReleaseFeed.localFallback(
                boardID: boardID,
                bootloaderVersion: bootloaderVersion,
                firmwareVersion: firmwareVersion)
        }
        activeManifest = manifest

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

    internal static func resolvedIndexFormat(for track: Track,
                                             entryPath: String) -> AudioFormat {
        if track.format.deviceDecodable {
            return track.format
        }
        if track.format != .unknown {
            return TranscodePolicy.conversionContainer(for: track.format)
        }
        return AudioInspection.format(
            forExtension: (entryPath as NSString).pathExtension)
    }

    internal static func plannedDestinationExtension(for urlExtension: String,
                                                      kind: LibraryKind,
                                                      format: AudioFormat) -> String {
        if kind != .games && kind != .settings && !format.deviceDecodable {
            switch TranscodePolicy.conversionContainer(for: format) {
            case .alac, .aacLC:
                return "m4a"
            case .mp3:
                return "mp3"
            case .flac:
                return "flac"
            case .wav:
                return "wav"
            case .aiff:
                return "aiff"
            case .vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown:
                break
            }
        }
        return urlExtension
    }

    private func destinationPath(for url: URL, kind: LibraryKind,
                                 hash: ContentHash,
                                 format: AudioFormat = .unknown) -> String {
        let folder = Self.folder(for: kind)
        let base = url.deletingPathExtension().lastPathComponent
        let extensionName = Self.plannedDestinationExtension(
            for: url.pathExtension,
            kind: kind,
            format: format)
        let safeBase = base.isEmpty ? "track-\(hash.hex.prefix(8))" : base
        let initialName = extensionName.isEmpty
            ? safeBase
            : "\(safeBase).\(extensionName)"

        var candidate = "\(folder)/\(initialName)"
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

/// What §9.9's record takes from a Mac file's own tags and duration.
///
/// A field the file does not carry is empty or zero, never inferred: §9.9's
/// `Unknown//Unsorted` exists for exactly the file whose tags are absent, and a
/// made-up artist would put it in the wrong list.
private struct IndexFacts: Sendable {
    let title: String
    let artist: String
    let album: String
    let year: UInt16
    let track: UInt16
    let disc: UInt16
    let durationMilliseconds: UInt64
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

    /// §9.9's record fields as the file's own tags state them.
    ///
    /// Common metadata covers title, artist and album across the containers the
    /// device plays. Track and disc numbers are container-specific tags that
    /// AVFoundation's `commonKey` vocabulary has no key for — ID3's `TRCK`/`TPOS`,
    /// MP4's `trkn`/`disk` and FLAC's `TRACKNUMBER`/`DISCNUMBER` — so they are
    /// read from the file's own bytes by `DenPodIndexWriter`, which is where the
    /// record's two number fields are defined. A file that does not carry them
    /// is zero, never a guess: a wrong number decides an album's order, and a
    /// missing one falls back to the path.
    ///
    /// The duration is the asset's own, in milliseconds.
    static func indexFacts(for url: URL) async -> IndexFacts {
        await Task.detached(priority: .utility) {
            let asset = AVURLAsset(url: url)

            var title = ""
            var artist = ""
            var album = ""
            var year: UInt16 = 0
            var durationMilliseconds: UInt64 = 0
            let numbers = DenPodIndexWriter.numbers(at: url)

            if let duration = try? await asset.load(.duration) {
                let seconds = duration.seconds
                if seconds.isFinite, seconds > 0 {
                    durationMilliseconds = UInt64((seconds * 1000).rounded())
                }
            }

            if let items = try? await asset.load(.commonMetadata) {
                for item in items {
                    guard let key = item.commonKey,
                          let text = try? await item.load(.stringValue) else {
                        continue
                    }
                    switch key {
                    case .commonKeyTitle:
                        title = text
                    case .commonKeyArtist:
                        artist = text
                    case .commonKeyAlbumName:
                        album = text
                    case .commonKeyCreationDate:
                        let digits = text.prefix(4)
                        if digits.count == 4 { year = UInt16(digits) ?? 0 }
                    default:
                        break
                    }
                }
            }

            return IndexFacts(title: title,
                              artist: artist,
                              album: album,
                              year: year,
                              track: numbers.track,
                              disc: numbers.disc,
                              durationMilliseconds: durationMilliseconds)
        }.value
    }

    static func format(forExtension pathExtension: String) -> AudioFormat {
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

// MARK: - §7.5's cover, in the order it prefers

/// Where a cover's bytes come from, before anything is rendered.
///
/// §7.5: "Cover art comes from the file's own metadata first, and only for files
/// that have none does the app look it up in a metadata database." The database
/// is not consulted here at all — it is a network call with its own decision —
/// so this is the first two rungs only: the file's own art, then a cover a person
/// put beside the album. A file with neither returns nil and §7.5's `lookUp`
/// stays available to the caller.
private enum CoverArt {

    static func imageData(for url: URL) async -> Data? {
        if let embedded = await embeddedArtwork(for: url) { return embedded }
        return folderArtwork(beside: url)
    }

    /// APIC in ID3, `covr` in iTunes/MP4, `artwork` in QuickTime. The common
    /// `commonKeyArtwork` is tried first because it is the one key AVFoundation
    /// maps across containers; the per-container keys catch art it did not.
    private static func embeddedArtwork(for url: URL) async -> Data? {
        let asset = AVURLAsset(url: url)

        if let items = try? await asset.load(.commonMetadata) {
            for item in items where item.commonKey == .commonKeyArtwork {
                if let data = try? await item.load(.dataValue), !data.isEmpty {
                    return data
                }
            }
        }

        let formats: [AVMetadataFormat] = [
            .id3Metadata, .iTunesMetadata, .quickTimeMetadata,
        ]
        for format in formats {
            guard let items = try? await asset.loadMetadata(for: format) else {
                continue
            }
            for item in items {
                guard let data = try? await item.load(.dataValue),
                      isImage(data) else { continue }
                return data
            }
        }
        return nil
    }

    /// The formats' own metadata holds text and numbers too; only the artwork
    /// item's bytes are an image, and its signature is what says so. The three
    /// signatures cover what taggers write: JPEG, PNG and GIF, with BMP and TIFF
    /// as the two older ones still found on disk.
    private static func isImage(_ data: Data) -> Bool {
        guard data.count >= 4 else { return false }
        let b = [UInt8](data.prefix(4))
        return (b[0] == 0xFF && b[1] == 0xD8)                     // JPEG
            || (b[0] == 0x89 && b[1] == 0x50 && b[2] == 0x4E && b[3] == 0x47)
            || (b[0] == 0x47 && b[1] == 0x49 && b[2] == 0x46)     // GIF
            || (b[0] == 0x42 && b[1] == 0x4D)                     // BMP
            || (b[0] == 0x49 && b[1] == 0x49 && b[2] == 0x2A)     // TIFF LE
            || (b[0] == 0x4D && b[1] == 0x4D && b[2] == 0x00)     // TIFF BE
    }

    /// A cover a person put beside the album. The three names are the ones a
    /// folder of music actually uses; matching is case-insensitive so `Cover.PNG`
    /// from another machine still counts.
    private static func folderArtwork(beside url: URL) -> Data? {
        let directory = url.deletingLastPathComponent()
        guard let entries = try? FileManager.default.contentsOfDirectory(
                  atPath: directory.path) else {
            return nil
        }
        for wanted in ["cover.jpg", "cover.png", "folder.jpg"] {
            guard let match = entries.first(where: {
                $0.lowercased() == wanted
            }) else { continue }
            if let data = try? Data(contentsOf: directory
                .appendingPathComponent(match)), !data.isEmpty {
                return data
            }
        }
        return nil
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
