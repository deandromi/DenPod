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
import os

/// The sidebar's destinations (§4.3's sections, with the update flow added).
public enum SidebarSection: String, CaseIterable, Identifiable, Sendable {
    case albums
    case artists
    case tracks
    case playlists
    case history
    case discover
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
        case .discover: return "Discover"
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
        case .discover: return "safari"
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

/// The exact result of asking Service Mode for write access, so a caller
/// never writes blindly into a disk that is still read-only: only
/// `.unlocked` means the volume accepts writes.
public enum ServiceUnlockOutcome: Equatable, Sendable {
    case unlocked
    case awaitingHardwareConfirm
    case failed(String)
}

/// The window's state: settings, the staged library, the device and the sync.
@Observable
@MainActor
public final class CompanionStore {

    // MARK: - collaborators

    public let monitor: DeviceMonitor

    @ObservationIgnored private let preferencesStore: CompanionPreferencesStore
    @ObservationIgnored private let podcastStore: PodcastStore
    @ObservationIgnored private let lyricsLookupTransport: (any HTTPTransport)?
    @ObservationIgnored private let artworkTransport: (any HTTPTransport)?
    @ObservationIgnored private let deviceEjector: DeviceEjector

    /// The stale-temporary sweep `startSync()` awaits before taking its
    /// plan, or nil for the production detached `SyncExecutor` sweep.
    /// Injectable so a test can park a sync inside the sweep — the window
    /// where the single-flight guard and the device recheck must hold —
    /// and release it deterministically, instead of racing directory
    /// mutations amid an active deletion.
    @ObservationIgnored private let staleTemporarySweeper: (@Sendable (URL) async -> Void)?

    @ObservationIgnored private nonisolated let testRootToCleanUp: URL?
    @ObservationIgnored private nonisolated let testPreferencesSuiteToCleanUp: String?
    @ObservationIgnored private var preferencesLoaded = false
    @ObservationIgnored private var podcastFeedsLoaded = false
    @ObservationIgnored private var lastPodcastPersistFailure: String?
    @ObservationIgnored private let syncCancellationLock = OSAllocatedUnfairLock(initialState: false)
    @ObservationIgnored private var prefetchTask: Task<Void, Never>?
    @ObservationIgnored private var artworkFetchTask: Task<ArtworkBatchResult, Never>?
    @ObservationIgnored private let artworkCancellationLock = OSAllocatedUnfairLock(initialState: false)

    public var isShowingFirstInstall: Bool = false
    public var isShowingRepair: Bool = false
    public var deviceWizardActive: Bool { isShowingFirstInstall || isShowingRepair }

    /// One rule for the sidebar, application menu and menu bar extra.
    private var activeImports = 0
    public var preparingLibrary: Bool {
        activeImports > 0 || !downloadingEpisodeIDs.isEmpty || isFetchingArtwork || isFetchingLyrics
    }

    public var canStartLibrarySync: Bool {
        monitor.connectedDevice != nil && isSnapshotLoaded
            && !deviceWizardActive && !preparingLibrary && !isSyncStarting && !isSyncing
            && overflowBytes == nil && !(isServiceMode && serviceModeReadOnly)
            && (pendingCount > 0 || settingsAndPlaylistsDirty || !pendingDeviceRemovalPaths.isEmpty)
    }
    public private(set) var hasCompletedFirstInstall: Bool

    // MARK: - navigation and appearance

    public var selectedSection: SidebarSection = .albums
    public var selectedTrackID: String?
    public var accent: DenPodAccent = .terracotta {
        didSet { noteSettingsFieldEdited(.accent) }
    }
    public var density: LibraryDensity = .compact {
        didSet { persistPreferences() }
    }

    // MARK: - settings

    /// One device-settings field a person can edit, for `dirtySettingsFields`.
    /// Hydration from the device applies only the fields NOT in that set, so
    /// an edit made before or during a device read survives it.
    public struct SettingsFields: OptionSet, Sendable {
        public let rawValue: UInt32
        public init(rawValue: UInt32) { self.rawValue = rawValue }
        public static let accent = SettingsFields(rawValue: 1 << 0)
        public static let showFormat = SettingsFields(rawValue: 1 << 1)
        public static let shuffle = SettingsFields(rawValue: 1 << 2)
        public static let backlightTimeout = SettingsFields(rawValue: 1 << 3)
        public static let brightness = SettingsFields(rawValue: 1 << 4)
        public static let sleepTimer = SettingsFields(rawValue: 1 << 5)
        public static let batteryIcon = SettingsFields(rawValue: 1 << 6)
        public static let volume = SettingsFields(rawValue: 1 << 7)
        public static let volumeLimit = SettingsFields(rawValue: 1 << 8)
        public static let eqPreset = SettingsFields(rawValue: 1 << 9)
        public static let repeatMode = SettingsFields(rawValue: 1 << 10)
        public static let replayGain = SettingsFields(rawValue: 1 << 11)
        public static let albumViewList = SettingsFields(rawValue: 1 << 12)
        public static let eqCustom = SettingsFields(rawValue: 1 << 13)
        public static let playerLayout = SettingsFields(rawValue: 1 << 14)
        public static let progressStyle = SettingsFields(rawValue: 1 << 15)
    }

    public var convertAllToAAC320: Bool = false {
        didSet {
            if oldValue != convertAllToAAC320 { recomputePlan() }
            persistPreferences()
        }
    }
    public var playerLayout: DeviceSettings.PlayerLayout = .besideCover {
        didSet { noteSettingsFieldEdited(.playerLayout) }
    }
    public var progressStyle: DeviceSettings.ProgressStyle = .studio {
        didSet { noteSettingsFieldEdited(.progressStyle) }
    }
    public var showFormatAndBitrate: Bool = true {
        didSet { noteSettingsFieldEdited(.showFormat) }
    }
    public var smartShuffling: Bool = false {
        didSet { noteSettingsFieldEdited(.shuffle) }
    }
    public var scrobblingEnabled: Bool = false {
        didSet { persistPreferences() }
    }
    public var backlightTimeoutSeconds: Int = 15 {
        didSet { noteSettingsFieldEdited(.backlightTimeout) }
    }
    public var backlightBrightness: DeviceSettings.BacklightBrightness = .medium {
        didSet { noteSettingsFieldEdited(.brightness) }
    }
    public var sleepTimerMinutes: Int = 0 {
        didSet { noteSettingsFieldEdited(.sleepTimer) }
    }
    public var batteryIconVisibility: DeviceSettings.BatteryIconVisibility = .whenCharging {
        didSet { noteSettingsFieldEdited(.batteryIcon) }
    }
    /// The volume the device settings carry (0…255). Kept here and
    /// round-tripped, never replaced with a constant when settings are
    /// written back, so a settings sync cannot clobber the device's volume.
    public var volume255: UInt8 = 200 {
        didSet { noteSettingsFieldEdited(.volume) }
    }
    public var volumeLimitEnabled: Bool = false {
        didSet { noteSettingsFieldEdited(.volumeLimit) }
    }
    public var equalizerPreset: String = "Off" {
        didSet { noteSettingsFieldEdited(.eqPreset) }
    }
    public var repeatMode: DeviceSettings.RepeatMode = .off {
        didSet { noteSettingsFieldEdited(.repeatMode) }
    }
    public var replayGainMode: DeviceSettings.ReplayGainMode = .off {
        didSet { noteSettingsFieldEdited(.replayGain) }
    }
    public var albumViewList: Bool = false {
        didSet { noteSettingsFieldEdited(.albumViewList) }
    }
    public var eqCustomActive: Bool = false {
        didSet { noteSettingsFieldEdited(.eqCustom) }
    }
    public var eqCustomBands: [Int8] = [0, 0, 0, 0, 0] {
        didSet { noteSettingsFieldEdited(.eqCustom) }
    }
    public var metadataLookupEnabled: Bool = false {
        didSet { persistPreferences() }
    }
    /// Opt-in LRCLIB synced lyrics lookup. Off by default: no lyrics request
    /// leaves the Mac until the person turns this on and explicitly asks for
    /// lyrics. Metadata lookup does not enable lyrics network access.
    public var lyricsLookupEnabled: Bool = false {
        didSet { persistPreferences() }
    }
    /// Folders recently chosen for import, most recent first. Stored with the
    /// rest of the companion's local preferences, never on the device.
    public var recentFolders: [String] = [] {
        didSet { persistPreferences() }
    }

    /// Write the companion-only preferences whenever one changes after the
    /// initial load. The initial hydration happens with `preferencesLoaded`
    /// false so it cannot persist what it just read. An edit of
    /// `updateFeedURL` itself is the person's explicit feed choice and
    /// persists with that provenance; every other edit carries the URL along
    /// without claiming a choice.
    private func persistPreferences(explicitUpdateFeedURLChoice: Bool = false) {
        guard preferencesLoaded else { return }
        let preferences = CompanionPreferences(
            density: CompanionPreferences.Density(rawValue: density.rawValue)
                ?? .compact,
            convertAllToAAC320: convertAllToAAC320,
            metadataLookupEnabled: metadataLookupEnabled,
            scrobblingEnabled: scrobblingEnabled,
            scrobbleProvider: scrobbleProvider.rawValue,
            updateFeedURL: updateFeedURL,
            lyricsLookupEnabled: lyricsLookupEnabled,
            recentFolders: recentFolders)
        preferencesStore.save(
            preferences,
            explicitUpdateFeedURLChoice: explicitUpdateFeedURLChoice)
    }

    /// Persist the podcast subscriptions on every mutation after the initial
    /// load, including a direct `podcastFeeds.append(...)` from a view.
    /// Returns the readable failure message when the save failed (and records
    /// it for callers whose own success status would otherwise overwrite it).
    @discardableResult
    private func persistPodcastFeeds() -> String? {
        guard podcastFeedsLoaded else { return nil }
        do {
            try podcastStore.save(podcastFeeds)
            lastPodcastPersistFailure = nil
            return nil
        } catch {
            let message = "Podcast subscriptions could not be saved: "
                + error.localizedDescription
            lastPodcastPersistFailure = message
            statusMessage = message
            return message
        }
    }

    /// Fields edited since the last clean hydration/write. Captured by
    /// `reloadDevice()` before its first `await` and consulted again after,
    /// so neither a pre-read edit nor one made during "Reading device…"
    /// is overwritten by the device's values.
    @ObservationIgnored var dirtySettingsFields: SettingsFields = []

    /// Playlists edited since the last clean hydration/write, tracked
    /// apart from the settings fields because hydration merges local
    /// playlists under the device's instead of replacing them.
    @ObservationIgnored private var playlistsDirty = false

    /// The device whose playlist list `playlistsDirty` belongs to. Nil while
    /// the dirty edits were made with no device connected. Dirty playlist
    /// edits are authority only for the device they were made on: switching
    /// devices or disconnecting clears them so the next device's playlists
    /// hydrate cleanly instead of a stale list replacing its `.m3u` files.
    @ObservationIgnored private var playlistDirtyDeviceID: String?

    private func markPlaylistsDirty() {
        let currentDeviceID = monitor.connectedDevice?.id
        if !playlistsDirty || playlistDirtyDeviceID == nil {
            playlistDirtyDeviceID = currentDeviceID
        }
        playlistsDirty = true
        settingsAndPlaylistsDirty = true
    }

    private func clearPlaylistDirtyState() {
        playlistsDirty = false
        playlistDirtyDeviceID = nil
        settingsAndPlaylistsDirty = !dirtySettingsFields.isEmpty
    }

    /// True while `applyDeviceSettings`/`hydrateDeviceSettings` assigns
    /// fields: those assignments are the device's values arriving, not
    /// edits, and must not mark themselves dirty.
    @ObservationIgnored private var isApplyingDeviceSettings = false

    /// Bumped on every settings edit (field edit or `markSettingsChanged()`).
    /// `reloadDevice()` captures it before awaiting and compares after, so
    /// an edit landing mid-read is known even when it named no field.
    @ObservationIgnored private var settingsEditGeneration: UInt64 = 0

    private func noteSettingsFieldEdited(_ field: SettingsFields) {
        guard !isApplyingDeviceSettings else { return }
        dirtySettingsFields.insert(field)
        settingsEditGeneration &+= 1
        settingsAndPlaylistsDirty = true
    }

    // MARK: - playlists, podcasts and Service Mode

    public var playlists: [DenPodPlaylist] = []
    public var podcastFeeds: [PodcastFeed] = [] {
        didSet {
            podcastFeedsGeneration &+= 1
            _ = persistPodcastFeeds()
        }
    }
    /// Bumped on every `podcastFeeds` mutation. `refreshPodcastFeeds()`
    /// captures it before its await and compares after, so a feed added or
    /// removed while the refresh was on the wire (Add Feed, an OPML import)
    /// is merged instead of overwritten by a result computed from the old
    /// array.
    @ObservationIgnored private var podcastFeedsGeneration: UInt64 = 0
    public private(set) var isRefreshingPodcasts: Bool = false
    public var scrobbleProvider: ScrobbleProviderKind = .listenBrainz {
        didSet { persistPreferences() }
    }
    public var listenBrainzToken: String = ""
    public var lastFMAPIKey: String = ""
    public var lastFMSessionKey: String = ""
    public var lastFMAPISecret: String = ""
    public private(set) var pendingScrobbleCount: Int = 0
    public private(set) var lastScrobbledSequence: UInt32 = 0
    public private(set) var importedScrobbles: [ScrobbleEntry] = []
    /// True while a scrobble flush is on the wire. A second flush asked for
    /// mid-flight would read the same outbox and send the same plays again,
    /// so it is refused rather than queued.
    public private(set) var isFlushingScrobbles: Bool = false
    /// Identities the service accepted this session whose local cleanup is
    /// unconfirmed, for the case no volume is mounted to hold
    /// `ScrobbleHistoryStore`'s tombstone file. Session memory only: a
    /// relaunch with no volume is the documented at-least-once window, not
    /// an exactly-once claim.
    @ObservationIgnored private var sessionSentIdentities: Set<String> = []
    /// The aggregated listening history the History section shows (§2.7):
    /// ring plays, imported plays and last positions, merged without
    /// double-counting by `ListeningHistory.build`. Rebuilt whenever the
    /// sources change (state-log import, device refresh, scrobble flush);
    /// it is a view of imported data, never a second library (§7.3).
    public private(set) var listeningHistory: ListeningHistorySummary = .empty
    public private(set) var lastStateLogFailure: StateLogFailure?
    /// Fetched cover art by content hash, bounded to the 64 most recent
    /// entries: `didSet` tracks insertion order in `fetchedCoverOrder` and
    /// evicts the oldest past the cap, so a long session cannot grow this
    /// cache without limit. Writers elsewhere are untouched — any write to
    /// the dictionary goes through the same accounting.
    public var fetchedCovers: [ContentHash: Data] = [:] {
        didSet {
            guard !isEvictingCovers else { return }
            fetchedCoverOrder = fetchedCoverOrder.filter {
                fetchedCovers[$0] != nil
            }
            let known = Set(fetchedCoverOrder)
            for key in fetchedCovers.keys where !known.contains(key) {
                fetchedCoverOrder.append(key)
            }
            evictFetchedCoversIfNeeded()
        }
    }

    @ObservationIgnored private var fetchedCoverOrder: [ContentHash] = []
    @ObservationIgnored private var isEvictingCovers = false

    private func evictFetchedCoversIfNeeded() {
        guard !isEvictingCovers, fetchedCovers.count > 64 else { return }
        isEvictingCovers = true
        defer { isEvictingCovers = false }
        while fetchedCovers.count > 64, let oldest = fetchedCoverOrder.first {
            fetchedCoverOrder.removeFirst()
            fetchedCovers.removeValue(forKey: oldest)
        }
        while fetchedCovers.count > 64, let anyKey = fetchedCovers.keys.first {
            fetchedCovers.removeValue(forKey: anyKey)
            fetchedCoverOrder.removeAll { $0 == anyKey }
        }
    }
    public private(set) var downloadingEpisodeIDs: Set<String> = []
    public private(set) var serviceModeStatus: ServiceModeStatus?
    /// Why the last explicit Service Mode query failed, when it did. The
    /// status is then unknown (`serviceModeStatus == nil`) rather than a
    /// fabricated "read-only, can unlock".
    public private(set) var serviceModeStatusError: String?
    public private(set) var serviceModeAwaitingConfirm: Bool = false
    public private(set) var settingsAndPlaylistsDirty: Bool = false
    public let editorialCache: EditorialCacheStore
    /// The permanent store device memory pins are imported into and the
    /// Discover views read. Injected by tests; under XCTest the default points
    /// inside the per-test temporary root instead of Application Support.
    public let memoryPinStore: MemoryPinStore
    /// The permanent store for personal liner notes. Injected by tests so a
    /// suite never reads or writes the person's real notes.
    public let personalLinerNotesStore: PersonalLinerNotesStore
    public private(set) var activeManifest: UpdateManifest?

    // MARK: - batch artwork, lyrics and podcast lookup state

    public private(set) var isFetchingArtwork: Bool = false
    public private(set) var artworkBatchProgress: ArtworkBatchProgress?
    public var artworkStatusMessage: String?
    public private(set) var isFetchingLyrics: Bool = false
    public private(set) var storageBreakdown: StorageBreakdown?
    /// The release manifest bundled with this app build, loaded from
    /// `BundledReleaseArtifacts.discover()`'s manifest. Kept separately from
    /// `activeManifest` (which an online feed may replace) so bundled-artifact
    /// verification always has the manifest matching the bundle.
    public private(set) var bundledManifest: UpdateManifest?

    /// Where §7.8's startup check looks for a release when the environment does
    /// not point somewhere else: the manifest published with the project's
    /// latest official GitHub release.
    public static let defaultUpdateFeedURL =
        "https://github.com/deandromi/DenPod/releases/latest/download/denpod-update-manifest"

    public var updateFeedURL: String =
        ProcessInfo.processInfo.environment["DENPOD_UPDATE_URL"]
        ?? CompanionStore.defaultUpdateFeedURL {
        didSet { persistPreferences(explicitUpdateFeedURLChoice: true) }
    }

    // MARK: - the staged library and the device

    /// Tracks chosen from the Mac this session. §7.3 forbids a shadow database;
    /// this list is the window's memory, not a second library.
    @ObservationIgnored private var stagedContentHashes = Set<ContentHash>()
    public private(set) var stagedTracks: [Track] = []

    /// Device entries projected as tracks for the library browser and the
    /// batch actions. The hash is the entry's source identity so the planner
    /// and the cover cache agree with what the device already holds; the
    /// format comes from the path's extension and the rate/depth are the
    /// neutral defaults the device plays natively.
    public var deviceTracks: [Track] {
        deviceSnapshot.entries.map { entry in
            Track(contentHash: entry.sourceHash,
                  path: entry.path,
                  bytes: entry.bytes,
                  format: AudioInspection.format(
                      forExtension: (entry.path as NSString).pathExtension),
                  sampleRate: 48_000,
                  bitDepth: 16,
                  kind: entry.kind)
        }
    }

    /// Staged tracks plus device-only tracks, deduplicated by content hash and
    /// folded path, with the staged copy winning on either match.
    public var libraryTracks: [Track] {
        var result = stagedTracks
        let stagedHashes = Set(stagedTracks.map(\.contentHash))
        let stagedPaths = Set(stagedTracks.map { Self.foldedPathKey($0.path) })
        for track in deviceTracks {
            if stagedHashes.contains(track.contentHash) { continue }
            if stagedPaths.contains(Self.foldedPathKey(track.path)) { continue }
            result.append(track)
        }
        return result
    }

    /// True when this track is represented by a staged copy (by content
    /// identity or by the same folded path). Device-only entries are false.
    public func isStaged(_ track: Track) -> Bool {
        let folded = Self.foldedPathKey(track.path)
        return stagedTracks.contains { staged in
            staged.contentHash == track.contentHash
                || Self.foldedPathKey(staged.path) == folded
        }
    }

    /// Device-only tracks selected for deletion on the next sync. Passed to
    /// `SyncPlanner.plan(removeDevicePaths:)`; staged removals never touch it.
    public var pendingDeviceRemovalPaths: Set<String> = [] {
        didSet {
            if pendingDeviceRemovalPaths.isEmpty {
                pendingDeviceRemovalIdentities.removeAll()
                pendingDeviceRemovalDeviceID = nil
            } else {
                let remaining = Set(pendingDeviceRemovalPaths.map {
                    SyncPlanner.foldedDevicePath($0)
                })
                pendingDeviceRemovalIdentities = pendingDeviceRemovalIdentities
                    .filter { remaining.contains($0.key) }
            }
        }
    }

    /// The content each pending removal was chosen against, keyed by folded
    /// path, and the device it was chosen on. A replacement copied to the same
    /// path has a different identity and clears the pending removal instead of
    /// letting the next sync delete it; a different device never inherits it.
    @ObservationIgnored private var pendingDeviceRemovalIdentities: [String: ContentHash] = [:]
    @ObservationIgnored private var pendingDeviceRemovalDeviceID: String?

    /// Remove tracks from the library: staged copies leave the staging list,
    /// device-only entries are scheduled for removal on the next sync.
    public func removeFromLibrary(_ tracks: [Track]) {
        guard !tracks.isEmpty else { return }
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }
        var scheduledDeviceRemovals = 0
        for track in tracks {
            if isStaged(track) {
                let ids = stagedTracks.filter { staged in
                    staged.contentHash == track.contentHash
                        || Self.foldedPathKey(staged.path)
                            == Self.foldedPathKey(track.path)
                }.map(\.contentHash)
                for id in ids {
                    removeStagedTrack(id: id)
                }
            } else {
                let foldedTrackPath = SyncPlanner.foldedDevicePath(track.path)
                let matchedEntry = deviceSnapshot.entries.first { entry in
                    SyncPlanner.foldedDevicePath(entry.path) == foldedTrackPath
                } ?? deviceSnapshot.entries.first { entry in
                    entry.sourceHash == track.contentHash
                }
                // Only schedule a path that is actually in the snapshot; an
                // entry already gone must not become a removal of whatever
                // later takes its name.
                guard let matchedEntry else { continue }
                let currentDeviceID = monitor.connectedDevice?.id
                if pendingDeviceRemovalDeviceID != currentDeviceID {
                    clearPendingDeviceRemovals()
                }
                if pendingDeviceRemovalDeviceID == nil {
                    pendingDeviceRemovalDeviceID = currentDeviceID
                }
                let foldedPath = SyncPlanner.foldedDevicePath(matchedEntry.path)
                pendingDeviceRemovalIdentities[foldedPath] = matchedEntry.sourceHash
                if pendingDeviceRemovalPaths.insert(matchedEntry.path).inserted {
                    scheduledDeviceRemovals += 1
                }
                if selectedTrackID == track.contentHash.hex {
                    selectedTrackID = nil
                }
            }
        }
        if scheduledDeviceRemovals > 0 {
            recomputePlan()
            statusMessage = scheduledDeviceRemovals == 1
                ? "Removal scheduled for the next sync."
                : "\(scheduledDeviceRemovals) removals scheduled for the next sync."
        }
    }

    /// Withdraw every device removal that has not run yet and recompute the
    /// plan so nothing on the device is deleted.
    public func cancelPendingDeviceRemovals() {
        guard !pendingDeviceRemovalPaths.isEmpty else { return }
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }
        clearPendingDeviceRemovals()
        recomputePlan()
        statusMessage = "Pending device removals cancelled."
    }

    private func clearPendingDeviceRemovals() {
        if pendingDeviceRemovalPaths.isEmpty {
            pendingDeviceRemovalIdentities.removeAll()
            pendingDeviceRemovalDeviceID = nil
        } else {
            pendingDeviceRemovalPaths.removeAll()
            pendingDeviceRemovalIdentities.removeAll()
            pendingDeviceRemovalDeviceID = nil
        }
    }

    /// Removals that belong to the device connected right now. A stale
    /// removal from a previous device is ignored even before the next reload
    /// gets a chance to clear it.
    private var activePendingDeviceRemovalPaths: Set<String> {
        guard let deviceID = monitor.connectedDevice?.id,
              pendingDeviceRemovalDeviceID == deviceID else { return [] }
        return pendingDeviceRemovalPaths
    }

    /// What the mounted device holds, as of the last read.
    public private(set) var deviceSnapshot: DeviceSnapshot = DeviceSnapshot(
        entries: [], freeBytes: 0)

    /// The device whose snapshot and playlists were last read cleanly.
    /// Nil while the first read for the connected device is still running
    /// (or after a disconnect / device change): until it is set, the
    /// snapshot is the empty placeholder the store starts with, and a
    /// settings-only sync must not write an index or playlists from it.
    public private(set) var snapshotLoadedDeviceID: String?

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

    /// True while a `reloadDevice()` read is in flight, so a sync asked to
    /// wait for the snapshot joins that read instead of starting a second.
    public private(set) var isReloading = false

    /// The in-flight reload (see `reloadDevice()`), and whether another
    /// caller arrived while it ran — so it runs once more after this one
    /// instead of the caller spin-waiting for the flag above.
    @ObservationIgnored private var reloadInFlightTask: Task<Void, Never>?
    @ObservationIgnored private var reloadPendingAfterCurrent = false
    @ObservationIgnored private var lastReloadResult = false

    /// The whole sync as computed before anything is written (§7.7).
    public private(set) var currentPlan: SyncPlan?

    public private(set) var isSyncing: Bool = false

    /// True from `startSync()`'s first synchronous step until it returns.
    /// `isSyncing` alone cannot guard a second start: it is only set once
    /// the reload and temporary sweep have finished, so a second press
    /// during those awaits passed the guard and ran a concurrent sync on
    /// the same volume (whose sweep could delete the first sync's live
    /// temporaries). Set synchronously before any await and held for the
    /// whole call, including preparation of a settings-only sync.
    public private(set) var isSyncStarting: Bool = false

    public private(set) var isCancellingSync: Bool = false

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

    /// Each staged track's channel count, measured with its rate at staging.
    /// `Track` carries no channel count (the planner does not need one), but
    /// the transcoder's automatic AAC bitrate does (mono caps at 160 kbps —
    /// see `TranscodePolicy.automaticAACBitrate`), and the sync builds its
    /// `TranscodeSource`s from the staged files, not from a re-inspection.
    @ObservationIgnored private var stagedChannels: [ContentHash: UInt32] = [:]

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
    /// Internal (not private) so the suite can assert the persisted-map
    /// merge and pruning directly; the app itself never reads it back out.
    @ObservationIgnored
    var sourceHashByDeviceHash: [ContentHash: ContentHash] = [:]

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

    @ObservationIgnored private var deviceFileHashByPath: [String: ContentHash] = [:]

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
    private func persistSyncIdentities(to mountURL: URL) {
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
    @ObservationIgnored private let serviceModeTransport: any ServiceModeTransport
    @ObservationIgnored private let secretStore: any SecretStore
    @ObservationIgnored private let firstInstallStore: any FirstInstallPreferenceStoring
    @ObservationIgnored private var settingsUpdatedUnixSeconds: UInt64 = 0

    /// The last state-log snapshot imported this session, and the index
    /// records its hashes were joined against. Retained so the history
    /// summary can be rebuilt after a flush or a device refresh without
    /// re-reading the state image; session memory only, like the staged
    /// library (§7.3).
    @ObservationIgnored private var lastStateLogSnapshot: StateLogSnapshot?
    @ObservationIgnored private var lastHistoryIndexTracks: [DenPodIndexTrack] = []

    /// The manifest bundled with this build (`DenPodUpdate.bin` in the app's
    /// Firmware resources, or a repository checkout's
    /// `build/release/denpod-update-manifest`), or nil when none is bundled.
    internal nonisolated static func loadBundledManifest() -> UpdateManifest? {
        func decode(at url: URL) -> UpdateManifest? {
            guard let data = try? Data(contentsOf: url) else { return nil }
            return try? UpdateManifest.decode([UInt8](data))
        }
        if let url = BundledReleaseArtifacts.discover().updateManifestURL,
           let manifest = decode(at: url) {
            return manifest
        }
        if let url = Bundle.main.url(forResource: "DenPodUpdate",
                                     withExtension: "bin"),
           let manifest = decode(at: url) {
            return manifest
        }
        return nil
    }

    /// Test detection: under XCTest the store defaults to isolated preferences
    /// and a temporary Application Support stand-in unless the test injects
    /// its own stores, so one suite cannot pollute another or the real app.
    internal nonisolated static var isRunningUnderXCTest: Bool {
        let environment = ProcessInfo.processInfo.environment
        return environment["XCTestConfigurationFilePath"] != nil
            || environment["XCTestBundlePath"] != nil
            || NSClassFromString("XCTestCase") != nil
    }

    public init(monitor: DeviceMonitor = DeviceMonitor(),
                serviceModeTransport: (any ServiceModeTransport)? = nil,
                secretStore: (any SecretStore)? = nil,
                firstInstallStore: (any FirstInstallPreferenceStoring)? = nil,
                preferencesStore: CompanionPreferencesStore? = nil,
                podcastStore: PodcastStore? = nil,
                editorialCache: EditorialCacheStore? = nil,
                lyricsLookupTransport: (any HTTPTransport)? = nil,
                artworkTransport: (any HTTPTransport)? = nil,
                deviceEjector: DeviceEjector = DeviceEjector(),
                staleTemporarySweeper: (@Sendable (URL) async -> Void)? = nil,
                memoryPinStore: MemoryPinStore? = nil,
                personalLinerNotesStore: PersonalLinerNotesStore? = nil) {
        let runningTests = Self.isRunningUnderXCTest
        let testRoot: URL? = runningTests
            ? FileManager.default.temporaryDirectory.appendingPathComponent(
                "DenPodStore-\(UUID().uuidString)", isDirectory: true)
            : nil
        self.testRootToCleanUp = testRoot

        let resolvedSecretStore: any SecretStore
        if let secretStore {
            resolvedSecretStore = secretStore
        } else if runningTests {
            resolvedSecretStore = InMemorySecretStore()
        } else {
            resolvedSecretStore = KeychainSecretStore()
        }
        let resolvedFirstInstallStore: any FirstInstallPreferenceStoring
        if let firstInstallStore {
            resolvedFirstInstallStore = firstInstallStore
        } else if runningTests {
            resolvedFirstInstallStore = InMemoryFirstInstallPreferenceStore()
        } else {
            resolvedFirstInstallStore = UserDefaultsFirstInstallPreferenceStore()
        }

        let resolvedPreferencesStore: CompanionPreferencesStore
        if let preferencesStore {
            resolvedPreferencesStore = preferencesStore
            self.testPreferencesSuiteToCleanUp = nil
        } else if runningTests {
            let suite = "DenPodStorePreferencesTests-\(UUID().uuidString)"
            let defaults = UserDefaults(suiteName: suite) ?? .standard
            defaults.removePersistentDomain(forName: suite)
            self.testPreferencesSuiteToCleanUp = suite
            resolvedPreferencesStore = CompanionPreferencesStore(
                defaults: defaults, environment: [:])
        } else {
            self.testPreferencesSuiteToCleanUp = nil
            resolvedPreferencesStore = CompanionPreferencesStore()
        }
        self.preferencesStore = resolvedPreferencesStore

        if let podcastStore {
            self.podcastStore = podcastStore
        } else if let testRoot {
            self.podcastStore = PodcastStore(
                directoryURL: testRoot.appendingPathComponent("Podcasts",
                                                             isDirectory: true))
        } else {
            self.podcastStore = PodcastStore()
        }

        if let editorialCache {
            self.editorialCache = editorialCache
        } else if let testRoot {
            self.editorialCache = EditorialCacheStore(
                baseURL: testRoot.appendingPathComponent("EditorialCache",
                                                         isDirectory: true))
        } else {
            self.editorialCache = EditorialCacheStore()
        }

        if let memoryPinStore {
            self.memoryPinStore = memoryPinStore
        } else if let testRoot {
            self.memoryPinStore = MemoryPinStore(
                baseURL: testRoot.appendingPathComponent("MemoryPins",
                                                         isDirectory: true))
        } else {
            self.memoryPinStore = MemoryPinStore()
        }

        if let personalLinerNotesStore {
            self.personalLinerNotesStore = personalLinerNotesStore
        } else if let testRoot {
            self.personalLinerNotesStore = PersonalLinerNotesStore(
                baseURL: testRoot.appendingPathComponent("LinerNotes",
                                                         isDirectory: true))
        } else {
            self.personalLinerNotesStore = PersonalLinerNotesStore()
        }

        self.lyricsLookupTransport = lyricsLookupTransport
        self.artworkTransport = artworkTransport
        self.deviceEjector = deviceEjector
        self.staleTemporarySweeper = staleTemporarySweeper

        self.monitor = monitor
        self.firstInstallStore = resolvedFirstInstallStore
        self.hasCompletedFirstInstall = resolvedFirstInstallStore.hasCompletedFirstInstall
        self.secretStore = resolvedSecretStore
        self.serviceModeTransport = serviceModeTransport ?? HelperServiceModeTransport {
            monitor.connectedDevice?.bsdDisk
                ?? monitor.attachedDevice?.bsdDisks.first.map(DeviceSignature.rootDisk)
        }
        self.listenBrainzToken = resolvedSecretStore.read(account: "listenbrainz.token") ?? ""
        self.lastFMAPIKey = resolvedSecretStore.read(account: "lastfm.apiKey") ?? ""
        self.lastFMSessionKey = resolvedSecretStore.read(account: "lastfm.sessionKey") ?? ""
        self.lastFMAPISecret = resolvedSecretStore.read(account: "lastfm.apiSecret") ?? ""
        self.bundledManifest = Self.loadBundledManifest()

        // Hydrate the companion-only preferences and podcast subscriptions
        // before letting a mutation persist anything back.
        let loadedPreferences = resolvedPreferencesStore.load()
        self.density = LibraryDensity(rawValue: loadedPreferences.density.rawValue)
            ?? .compact
        self.convertAllToAAC320 = loadedPreferences.convertAllToAAC320
        self.metadataLookupEnabled = loadedPreferences.metadataLookupEnabled
        self.scrobblingEnabled = loadedPreferences.scrobblingEnabled
        self.scrobbleProvider = ScrobbleProviderKind(
            rawValue: loadedPreferences.scrobbleProvider) ?? .listenBrainz
        self.lyricsLookupEnabled = loadedPreferences.lyricsLookupEnabled
        self.updateFeedURL = loadedPreferences.updateFeedURL
        self.recentFolders = loadedPreferences.recentFolders
        do {
            self.podcastFeeds = try self.podcastStore.load()
            self.podcastFeedsLoaded = true
        } catch {
            // Keep persistence locked: the in-memory empty placeholder must
            // never replace a corrupt but recoverable subscriptions file.
            self.podcastFeedsLoaded = false
            self.statusMessage = "Saved podcast subscriptions could not be read: "
                + error.localizedDescription
                + " Changes are not saved until the file is repaired."
        }
        self.preferencesLoaded = true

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

    deinit {
        if let suite = testPreferencesSuiteToCleanUp {
            UserDefaults(suiteName: suite)?
                .removePersistentDomain(forName: suite)
        }
        if let testRootToCleanUp {
            try? FileManager.default.removeItem(at: testRootToCleanUp)
        }
    }

    public func presentFirstInstallIfNeeded() {
        guard !hasCompletedFirstInstall else { return }
        isShowingFirstInstall = true
    }

    public func presentFirstInstall() {
        guard !isSyncStarting, !isSyncing, !isShowingRepair else { return }
        isShowingFirstInstall = true
    }

    public func completeFirstInstallOnboarding() {
        firstInstallStore.markFirstInstallCompleted()
        hasCompletedFirstInstall = true
        isShowingFirstInstall = false
    }

    // MARK: - computed state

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
            // Persist under the per-track convention too so a cover fetched
            // from the editorial pane is found again after a restart and by
            // `writeCovers` for staged and device-only entries alike.
            _ = try? editorialCache.saveCoverData(
                data, forKey: ArtworkBatchService.trackCacheKey(for: track.contentHash))
            fetchedCovers[track.contentHash] = data
        }
    }

    /// Cover bytes for a track from the in-memory cache first, then the
    /// persistent editorial cache (album mapping or `track::<hash>` key).
    public func cachedArtwork(for hash: ContentHash) -> Data? {
        if let data = fetchedCovers[hash] { return data }
        return ArtworkBatchService.loadCachedCover(forTrackHash: hash,
                                                  from: editorialCache)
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
            volume255: volume255,
            albumViewList: albumViewList,
            showFormat: showFormatAndBitrate,
            replayGain: replayGainMode,
            eqCustomActive: eqCustomActive,
            eqCustomDB: eqCustomBands,
            updatedUnixSeconds: settingsUpdatedUnixSeconds,
            sleepTimerMinutes: sleepTimerMinutes,
            batteryIconVisibility: batteryIconVisibility,
            playerLayout: playerLayout,
            progressStyle: progressStyle
        )
    }

    /// Advance the settings timestamp past anything written before:
    /// `max(now, last + 1)`, so it is never 0 and never goes backwards or
    /// repeats within one second. `last` is seeded from the device's own
    /// `updatedUnixSeconds` when its settings are applied, so a pushed
    /// settings file is always strictly newer than the one it replaces.
    private func advanceSettingsTimestamp() {
        let now = UInt64(Date().timeIntervalSince1970)
        let next = settingsUpdatedUnixSeconds == UInt64.max
            ? now : settingsUpdatedUnixSeconds + 1
        settingsUpdatedUnixSeconds = max(now, next)
        if settingsUpdatedUnixSeconds == 0 {
            settingsUpdatedUnixSeconds = 1
        }
    }

    public func markSettingsChanged() {
        advanceSettingsTimestamp()
        settingsEditGeneration &+= 1
        settingsAndPlaylistsDirty = true
    }

    public func applyDeviceSettings(_ settings: DeviceSettings) {
        isApplyingDeviceSettings = true
        defer { isApplyingDeviceSettings = false }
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
        playerLayout = settings.playerLayout
        progressStyle = settings.progressStyle
        showFormatAndBitrate = settings.showFormat
        replayGainMode = settings.replayGain
        eqCustomActive = settings.eqCustomActive
        eqCustomBands = DeviceSettings.clampedEQBands(settings.eqCustomDB)
        sleepTimerMinutes = settings.sleepTimerMinutes
        batteryIconVisibility = settings.batteryIconVisibility
        volume255 = settings.volume255
        settingsUpdatedUnixSeconds = settings.updatedUnixSeconds
        dirtySettingsFields = []
        playlistsDirty = false
        playlistDirtyDeviceID = nil
        settingsAndPlaylistsDirty = false
    }

    /// Hydrate from the device's settings, field by field: every field the
    /// person has NOT edited takes the device's value (and its dirty flag
    /// clears with the assignment), every edited field keeps the person's
    /// value and stays dirty — including edits made while the read that
    /// produced `settings` was still in flight, which `dirtySettingsFields`
    /// has already recorded by the time this runs. The timestamp baseline
    /// only ever moves forwards.
    private func hydrateDeviceSettings(_ settings: DeviceSettings) {
        let dirty = dirtySettingsFields
        isApplyingDeviceSettings = true
        defer { isApplyingDeviceSettings = false }
        if !dirty.contains(.accent) {
            let index = Int(settings.accentIndex)
            if DenPodAccent.allCases.indices.contains(index) {
                accent = DenPodAccent.allCases[index]
            }
        }
        if !dirty.contains(.backlightTimeout) {
            backlightTimeoutSeconds = settings.backlight.seconds
        }
        if !dirty.contains(.brightness) {
            backlightBrightness = settings.brightness
        }
        if !dirty.contains(.shuffle) { smartShuffling = settings.shuffle }
        if !dirty.contains(.repeatMode) { repeatMode = settings.repeatMode }
        if !dirty.contains(.volumeLimit) {
            volumeLimitEnabled = settings.volumeLimit
        }
        if !dirty.contains(.eqPreset) {
            equalizerPreset = settings.eqPreset.displayName
        }
        if !dirty.contains(.albumViewList) {
            albumViewList = settings.albumViewList
        }
        if !dirty.contains(.playerLayout) { playerLayout = settings.playerLayout }
        if !dirty.contains(.progressStyle) { progressStyle = settings.progressStyle }
        if !dirty.contains(.showFormat) {
            showFormatAndBitrate = settings.showFormat
        }
        if !dirty.contains(.replayGain) {
            replayGainMode = settings.replayGain
        }
        if !dirty.contains(.eqCustom) {
            eqCustomActive = settings.eqCustomActive
            eqCustomBands = DeviceSettings.clampedEQBands(settings.eqCustomDB)
        }
        if !dirty.contains(.sleepTimer) {
            sleepTimerMinutes = settings.sleepTimerMinutes
        }
        if !dirty.contains(.batteryIcon) {
            batteryIconVisibility = settings.batteryIconVisibility
        }
        if !dirty.contains(.volume) { volume255 = settings.volume255 }
        settingsUpdatedUnixSeconds = max(settingsUpdatedUnixSeconds,
                                         settings.updatedUnixSeconds)
        settingsAndPlaylistsDirty = !dirtySettingsFields.isEmpty
            || playlistsDirty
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
        markPlaylistsDirty()
    }

    public func addTrack(_ path: String, toPlaylist named: String) {
        guard let normalizedPath = try? PlaylistCodec.normalizeTrackPath(path),
              let index = playlists.firstIndex(where: { $0.name == named }) else {
            return
        }
        if !playlists[index].trackPaths.contains(normalizedPath) {
            playlists[index].trackPaths.append(normalizedPath)
            markPlaylistsDirty()
        }
    }

    public func deletePlaylist(id: String) {
        let before = playlists.count
        playlists.removeAll { $0.id == id }
        if playlists.count != before {
            markPlaylistsDirty()
        }
    }

    private static func readablePlaylistError(_ error: Error) -> String {
        let text = (error as? LocalizedError)?.errorDescription
            ?? error.localizedDescription
        guard let first = text.first else { return "Playlist operation failed." }
        return first.uppercased() + text.dropFirst()
    }

    /// Rename one playlist; returns a readable error message on failure and
    /// nil when the rename is written to the local playlist list (which the
    /// next sync pushes to the device).
    public func renamePlaylist(id: String, to newName: String) -> String? {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            let message = "That playlist no longer exists."
            statusMessage = message
            return message
        }
        do {
            let safeName = try PlaylistCodec.sanitizeName(newName)
            guard !playlists.contains(where: {
                $0.id != id
                    && $0.name.caseInsensitiveCompare(safeName) == .orderedSame
            }) else {
                throw PlaylistError.duplicatePlaylistName(safeName)
            }
            try playlists[index].rename(to: safeName)
            playlists.sort {
                $0.name.localizedCaseInsensitiveCompare($1.name)
                    == .orderedAscending
            }
            markPlaylistsDirty()
            statusMessage = "Renamed playlist to \(safeName)."
            return nil
        } catch {
            let message = Self.readablePlaylistError(error)
            statusMessage = message
            return message
        }
    }

    public func removeTrack(at index: Int, fromPlaylistID id: String) {
        guard let playlistIndex = playlists.firstIndex(where: { $0.id == id })
        else { return }
        if playlists[playlistIndex].removeTrack(at: index) {
            markPlaylistsDirty()
        }
    }

    public func moveTrack(inPlaylistID id: String, from: Int, to: Int) {
        guard let playlistIndex = playlists.firstIndex(where: { $0.id == id })
        else { return }
        if playlists[playlistIndex].moveTrack(from: from, to: to) {
            markPlaylistsDirty()
        }
    }

    public func addTrack(_ path: String, toPlaylistID id: String) {
        guard let playlistIndex = playlists.firstIndex(where: { $0.id == id })
        else { return }
        do {
            if try playlists[playlistIndex].addTrack(path) {
                markPlaylistsDirty()
            }
        } catch {
            statusMessage = Self.readablePlaylistError(error)
        }
    }

    /// Import one `.m3u`/`.m3u8` file through `PlaylistTransfer`. Returns a
    /// readable error message on failure and nil on success.
    public func importPlaylistM3U(from url: URL) -> String? {
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return statusMessage
        }
        let scoped = url.startAccessingSecurityScopedResource()
        defer {
            if scoped { url.stopAccessingSecurityScopedResource() }
        }
        do {
            let playlist = try PlaylistTransfer.importM3U(from: url)
            let safeName = try PlaylistCodec.sanitizeName(playlist.name)
            guard !playlists.contains(where: {
                $0.name.caseInsensitiveCompare(safeName) == .orderedSame
            }) else {
                throw PlaylistError.duplicatePlaylistName(safeName)
            }
            playlists.append(DenPodPlaylist(name: safeName,
                                            trackPaths: playlist.trackPaths))
            playlists.sort {
                $0.name.localizedCaseInsensitiveCompare($1.name)
                    == .orderedAscending
            }
            markPlaylistsDirty()
            statusMessage = "Imported playlist \(safeName)."
            return nil
        } catch {
            let message = Self.readablePlaylistError(error)
            statusMessage = message
            return message
        }
    }

    /// The `#EXTM3U` text for one playlist, or nil when the playlist is gone
    /// or cannot be encoded. The caller chooses where to write it.
    public func exportPlaylistM3U(id: String) -> String? {
        guard let playlist = playlists.first(where: { $0.id == id }) else {
            statusMessage = "Playlist not found."
            return nil
        }
        do {
            return try PlaylistTransfer.exportM3U(playlist)
        } catch {
            statusMessage = Self.readablePlaylistError(error)
            return nil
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
            statusMessage = "DenPod returned to read-only Service Mode."
        } catch {
            statusMessage = error.localizedDescription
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

    /// Flush the pending plays to the connected service, at-least-once.
    ///
    /// The outbox is `.denpod/scrobbles.json` on the mounted volume plus this
    /// session's `importedScrobbles`. Three rules keep a retry honest:
    ///
    ///   * **Accepted plays are never re-sent.** The identities the service
    ///     accepted are recorded as tombstones (`scrobble-sent.json`) before
    ///     any local cleanup runs, so a cleanup that fails afterwards — a
    ///     pulled cable, a full volume — leaves a record a later flush reads
    ///     to skip the wire and retry only the removal. This is best-effort
    ///     deduplication, not exactly-once delivery: the window between the
    ///     service's acceptance and the tombstone write can still lose the
    ///     record, and no service-side idempotency key is claimed.
    ///   * **A corrupt store fails closed.** An unreadable outbox or
    ///     tombstone file stops the flush before anything is sent; reading
    ///     either as empty would re-send plays already accepted.
    ///   * **One flush at a time.** A second flush mid-flight would read the
    ///     same outbox and duplicate the send, so it is refused.
    @discardableResult
    public func flushPendingScrobbles(
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) async -> Int {
        guard scrobblingEnabled else { return 0 }
        guard !isFlushingScrobbles else {
            statusMessage = "A scrobble flush is already running."
            return 0
        }
        isFlushingScrobbles = true
        defer { isFlushingScrobbles = false }

        let mountURL = monitor.connectedDevice?.mountURL

        var mountedEntries: [ScrobbleEntry] = []
        var sentIdentities: Set<String> = sessionSentIdentities
        if let mountURL {
            do {
                mountedEntries = try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.read(from: mountURL)
                }.value
                sentIdentities.formUnion(try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.readSentIdentities(from: mountURL)
                }.value)
            } catch {
                statusMessage = "Could not read device scrobble history: \(error.localizedDescription)"
                return 0
            }
        }

        let sessionEntries = importedScrobbles
        let entries = mountedEntries + sessionEntries
        pendingScrobbleCount = entries.count
        guard !entries.isEmpty else { return 0 }

        // Tombstones whose plays are no longer in the outbox belong to a
        // cleanup that already succeeded (or a play that is gone); retiring
        // them keeps the record bounded and stops an old identity from
        // suppressing a future, genuinely new play with the same key.
        let staleIdentities = sentIdentities.subtracting(
            Set(entries.map(\.identity)))
        if !staleIdentities.isEmpty {
            sentIdentities.subtract(staleIdentities)
            sessionSentIdentities.subtract(staleIdentities)
            if let mountURL {
                try? await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.retireSent(staleIdentities, from: mountURL)
                }.value
            }
        }

        // Plays the service already accepted are never put on the wire
        // again; only their local cleanup is retried below.
        let toSend = entries.filter { !sentIdentities.contains($0.identity) }

        var sentCount = 0
        do {
            if !toSend.isEmpty {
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

                let client = ScrobbleClient(isEnabled: true, service: service,
                                            transport: transport)
                for entry in toSend {
                    client.enqueue(entry)
                }
                sentCount = try await client.flushPending()

                // Record what the service accepted BEFORE any cleanup, so a
                // cleanup failure afterwards cannot put these plays back on
                // the wire. Verified by read-back, like the watermark; a
                // record that cannot be written or verified leaves every
                // play in place and says so, rather than claiming a dedup
                // that was never persisted.
                let acceptedIdentities = Set(toSend.map(\.identity))
                if let mountURL {
                    try await Task.detached(priority: .utility) {
                        try ScrobbleHistoryStore.recordSent(toSend, to: mountURL)
                    }.value
                    let persisted = try await Task.detached(priority: .utility) {
                        try ScrobbleHistoryStore.readSentIdentities(from: mountURL)
                    }.value
                    guard acceptedIdentities.isSubset(of: persisted) else {
                        throw ScrobbleError.apiError(
                            "the scrobble sent record could not be verified; sent plays were kept and may be sent again")
                    }
                }
                sentIdentities.formUnion(acceptedIdentities)
                sessionSentIdentities.formUnion(acceptedIdentities)

                if let mountURL {
                    let recorded = ScrobbleHistoryStore.readWatermark(
                        from: mountURL, storedEntries: mountedEntries)
                    let highest = max(
                        max(recorded, lastScrobbledSequence),
                        entries.compactMap(\.sequence).max() ?? 0)
                    if highest > 0 {
                        try ScrobbleHistoryStore.writeWatermark(highest, to: mountURL)
                        let persisted = ScrobbleHistoryStore.readWatermark(from: mountURL)
                        guard persisted >= highest else {
                            throw ScrobbleError.apiError(
                                "the scrobble watermark could not be verified; sent plays were kept")
                        }
                    }
                }
            }

            // Local cleanup of everything accepted — this run's sends and any
            // earlier run whose cleanup failed. Entries appended while the
            // request was in flight are not touched: removeSent removes one
            // stored copy of each named entry and no other.
            let accepted = entries.filter { sentIdentities.contains($0.identity) }
            var remainingMounted: [ScrobbleEntry] = mountedEntries
            if let mountURL, !accepted.isEmpty {
                remainingMounted = try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.removeSent(accepted, from: mountURL)
                }.value
            }
            for entry in accepted {
                if let index = importedScrobbles.firstIndex(of: entry) {
                    importedScrobbles.remove(at: index)
                }
            }

            // Retire the tombstones only once the removal has run, so a
            // cleanup failure leaves them in place for the next flush.
            let retired = Set(accepted.map(\.identity))
            if !retired.isEmpty {
                sentIdentities.subtract(retired)
                sessionSentIdentities.subtract(retired)
                if let mountURL {
                    try await Task.detached(priority: .utility) {
                        try ScrobbleHistoryStore.retireSent(retired, from: mountURL)
                    }.value
                }
            }

            pendingScrobbleCount = remainingMounted.count + importedScrobbles.count
            rebuildListeningHistory(
                storedEntries: remainingMounted + importedScrobbles)
            if sentCount > 0 {
                statusMessage = "Scrobbled \(sentCount) play" + (sentCount == 1 ? "." : "s.")
                    + (pendingScrobbleCount > 0 ? " Newer plays remain pending." : "")
            } else {
                statusMessage = "Cleared \(accepted.count) already-sent play"
                    + (accepted.count == 1 ? "" : "s")
                    + " without re-sending."
                    + (pendingScrobbleCount > 0 ? " Newer plays remain pending." : "")
            }
            return sentCount
        } catch {
            if sentCount > 0 {
                statusMessage = "Scrobbled \(sentCount) play" + (sentCount == 1 ? "" : "s")
                    + ", but the local sent record or cleanup failed: \(error.localizedDescription)"
                    + " Pending plays were kept and may be sent again; delivery is at-least-once."
                return sentCount
            }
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
            do {
                let mountedTracks = try await Task.detached(priority: .utility) {
                    try DenPodIndexWriter.readTracks(at: indexURL)
                }.value
                tracks.append(contentsOf: mountedTracks)
            } catch {
                _ = importStateLogPins(snapshot.pins,
                                       indexTracks: lastHistoryIndexTracks)
                let message = "Could not read the device index; scrobble import stopped before its watermark changed: \(error.localizedDescription)"
                statusMessage = message
                return message
            }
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
                artist: facts.displayArtist,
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

        let importedPins = importStateLogPins(snapshot.pins,
                                              indexTracks: tracks)
        let pinNote = importedPins > 0
            ? " Imported \(importedPins) memory pin"
                + (importedPins == 1 ? "." : "s.")
            : ""

        // A relaunch starts with the watermark at 0; continue from what the
        // volume already records, or the same ring is imported all over
        // again (Oscar bug 3).
        if let mountURL = monitor.connectedDevice?.mountURL {
            do {
                let stored = try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.read(from: mountURL)
                }.value
                loadScrobbleWatermark(from: mountURL, storedEntries: stored)
            } catch {
                let message = "Could not read stored scrobbles; import stopped before its watermark changed: \(error.localizedDescription)" + pinNote
                statusMessage = message
                return message
            }
        }

        let imported = StateLogReader.scrobbleEntries(
            from: snapshot,
            indexTracks: tracks,
            afterSequence: lastScrobbledSequence
        )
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
                    appendSessionScrobbles(imported.entries)
                    pendingScrobbleCount += imported.entries.count
                }
            } else {
                storedEverywhere = false
                appendSessionScrobbles(imported.entries)
                pendingScrobbleCount = importedScrobbles.count
            }

            // The watermark advances only over plays that are durably
            // stored (or skipped by rule). A failed append must be retried
            // from the old watermark — advancing past plays that never
            // landed would lose them on the next launch — and the sequence
            // each stored entry carries keeps the retry from appending what
            // did land.
            if storedEverywhere {
                if imported.maxSequence > lastScrobbledSequence {
                    lastScrobbledSequence = imported.maxSequence
                }
                persistScrobbleWatermarkIfMounted()
                // Plays this session held only because the volume refused
                // them are durably stored now; drop the session copies so
                // the pending count and the next flush do not see the same
                // play twice (the flush also dedups by identity on the
                // wire, but the count must be honest before that).
                let storedIdentities = Set(imported.entries.map(\.identity))
                importedScrobbles.removeAll {
                    storedIdentities.contains($0.identity)
                }
                if let mountURL = monitor.connectedDevice?.mountURL {
                    let mountedCount = (try? ScrobbleHistoryStore.read(from: mountURL).count) ?? 0
                    pendingScrobbleCount = mountedCount + importedScrobbles.count
                } else {
                    pendingScrobbleCount = importedScrobbles.count
                }
            }

            rebuildListeningHistory(
                storedEntries: await storedScrobbleEntriesForHistory())

            let count = imported.entries.count
            let message = "Imported \(count) scrobble" + (count == 1 ? "" : "s")
                + " from 0xDF bank \(snapshot.activeBank) (seq \(imported.maxSequence))." + pinNote
            statusMessage = message
            return message
        }

        // Nothing new to import, but the snapshot's ring and resumes are
        // still history worth showing (e.g. after a flush cleared the
        // stored entries, or a state image is re-imported). The watermark
        // may still have advanced past records that were skipped (spoken,
        // or no index match); persisting it stops them being replayed.
        // Nothing was left unstored on this path, so advancing cannot lose
        // a play.
        if imported.maxSequence > lastScrobbledSequence {
            lastScrobbledSequence = imported.maxSequence
        }
        persistScrobbleWatermarkIfMounted()
        // The pending count is refreshed from the store even when nothing
        // new was imported: after a relaunch the stored plays are still
        // pending, and a count left at its session value would under-report
        // them.
        if let mountURL = monitor.connectedDevice?.mountURL {
            let mountedCount = (try? ScrobbleHistoryStore.read(from: mountURL).count) ?? 0
            pendingScrobbleCount = mountedCount + importedScrobbles.count
        } else {
            pendingScrobbleCount = importedScrobbles.count
        }
        rebuildListeningHistory(
            storedEntries: await storedScrobbleEntriesForHistory())

        let message: String
        if snapshot.scrobbles.isEmpty {
            message = "Read 0xDF bank \(snapshot.activeBank): no scrobble records found." + pinNote
        } else {
            message = "Read 0xDF bank \(snapshot.activeBank): \(snapshot.scrobbles.count) scrobble"
                + (snapshot.scrobbles.count == 1 ? "" : "s")
                + " (seq \(imported.maxSequence)), 0 new matched tracks." + pinNote
        }
        statusMessage = message
        return message
    }

    /// Import the device's memory pins from a state-log snapshot into the
    /// permanent `MemoryPinStore`, resolving each pin's display facts from the
    /// loaded index records by low content hash. Re-imports are no-ops: the
    /// store deduplicates on the device pin's `(hash, position, sequence)`
    /// tuple.
    @discardableResult
    private func importStateLogPins(_ pins: [DeviceMemoryPin],
                                    indexTracks: [DenPodIndexTrack]) -> Int {
        guard !pins.isEmpty else { return 0 }
        var tracksByLowHash: [UInt64: DenPodIndexTrack] = [:]
        for track in indexTracks where tracksByLowHash[track.contentHashLow] == nil {
            tracksByLowHash[track.contentHashLow] = track
        }
        do {
            return try memoryPinStore.importDevicePins(pins) { lowHash in
                guard let track = tracksByLowHash[lowHash] else { return nil }
                let filename = URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
                let title = track.title.isEmpty
                    ? (filename.isEmpty ? track.path : filename)
                    : track.title
                let artist = track.artist.isEmpty ? "Unknown Artist" : track.artist
                return (title: title,
                        artist: artist,
                        album: track.album.isEmpty ? nil : track.album)
            }
        } catch {
            return 0
        }
    }

    /// Append imported plays to the session list, skipping any whose stable
    /// identity is already there. A store failure leaves the watermark where
    /// it was, so the next import re-reads the same ring records; without
    /// this dedup the session list would hold the same play twice (the
    /// history merge dedups by sequence for display, but the flush count and
    /// the outbox must not double either).
    private func appendSessionScrobbles(_ entries: [ScrobbleEntry]) {
        for entry in entries {
            guard !importedScrobbles.contains(where: {
                $0.identity == entry.identity
            }) else { continue }
            importedScrobbles.append(entry)
        }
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

    private static func legacyPodcastEpisodeFileName(for episode: PodcastEpisode) -> String {
        let rawExt = episode.enclosureURL.pathExtension
        let ext = rawExt.isEmpty ? "mp3" : rawExt
        let safeStem = episode.title
            .map { $0.isLetter || $0.isNumber || $0 == "-" || $0 == " " ? $0 : "_" }
            .reduce("") { $0 + String($1) }
            .trimmingCharacters(in: .whitespacesAndNewlines)
        return (safeStem.isEmpty ? "episode" : safeStem) + ".\(ext)"
    }

    /// A deterministic, episode-specific file name: the sanitised title plus a
    /// short hash of the episode identity so same-title episodes (and titles
    /// that are prefixes of one another) never collide or match each other.
    internal static func podcastEpisodeFileName(for episode: PodcastEpisode) -> String {
        let legacy = legacyPodcastEpisodeFileName(for: episode)
        let stem = (legacy as NSString).deletingPathExtension
        let ext = (legacy as NSString).pathExtension
        let identity = [episode.id, episode.guid,
                        episode.enclosureURL.absoluteString]
            .joined(separator: "\u{1F}")
        let short = String(ContentHash.of(data: Data(identity.utf8)).hex.prefix(8))
        return "\(stem)-\(short).\(ext)"
    }

    private enum PodcastEpisodeDownloadOutcome {
        case staged
        case failed
        case skipped
    }

    private func downloadPodcastEpisode(
        _ episode: PodcastEpisode,
        client: PodcastFeedClient
    ) async -> PodcastEpisodeDownloadOutcome {
        guard !isSyncing, !isSyncStarting else { return .skipped }
        guard !downloadingEpisodeIDs.contains(episode.id) else { return .skipped }
        downloadingEpisodeIDs.insert(episode.id)
        defer { downloadingEpisodeIDs.remove(episode.id) }

        let fileName = Self.podcastEpisodeFileName(for: episode)
        let stagingDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod-Podcasts", isDirectory: true)
        let dest = stagingDir.appendingPathComponent(fileName)

        do {
            _ = try await client.downloadEpisode(episode, to: dest)
            let added = await addFiles(urls: [dest], kind: .podcasts)
            guard added > 0 else {
                statusMessage = "Podcast download skipped: the episode could not be staged."
                return .skipped
            }
            return .staged
        } catch {
            statusMessage = "Podcast download failed: \(error.localizedDescription)"
            return .failed
        }
    }

    public func downloadAndStagePodcastEpisode(
        _ episode: PodcastEpisode,
        client: PodcastFeedClient = PodcastFeedClient()
    ) async {
        _ = await downloadPodcastEpisode(episode, client: client)
    }

    /// Refresh every subscribed feed through `PodcastFeedRefresher`, keeping
    /// the old copy of any unreachable feed and persisting the result.
    ///
    /// The refreshed list is computed from the subscriptions as they were
    /// when the refresh started. When a feed was added, removed or reordered
    /// while the network was in flight, the result is merged into the current
    /// list by feed URL instead of replacing it, so the concurrent edit
    /// survives: a refreshed copy takes its own feed's place, a feed added
    /// mid-refresh keeps its place, and a feed removed mid-refresh stays
    /// removed.
    public func refreshPodcastFeeds(
        client: PodcastFeedClient = PodcastFeedClient()
    ) async {
        guard !isRefreshingPodcasts else { return }
        guard !podcastFeeds.isEmpty else {
            statusMessage = "No podcast feeds to refresh."
            return
        }
        isRefreshingPodcasts = true
        defer { isRefreshingPodcasts = false }
        statusMessage = "Refreshing \(podcastFeeds.count) podcast feed"
            + (podcastFeeds.count == 1 ? "…" : "s…")
        let generationAtStart = podcastFeedsGeneration
        let result = await PodcastFeedRefresher(client: client).refreshAll(podcastFeeds)
        if podcastFeedsGeneration == generationAtStart {
            podcastFeeds = result.feeds
        } else {
            let refreshedByURL = Dictionary(
                result.feeds.map { ($0.feedURL.absoluteString, $0) },
                uniquingKeysWith: { _, latest in latest })
            podcastFeeds = podcastFeeds.map {
                refreshedByURL[$0.feedURL.absoluteString] ?? $0
            }
        }
        if let saveFailure = lastPodcastPersistFailure {
            statusMessage = saveFailure
        } else if Task.isCancelled {
            statusMessage = "Podcast refresh cancelled."
        } else if result.failures.isEmpty {
            statusMessage = "Refreshed \(result.feeds.count) podcast feed"
                + (result.feeds.count == 1 ? "." : "s.")
        } else {
            let first = result.failures.first?.message ?? ""
            statusMessage = "Refreshed \(result.feeds.count) podcast feed"
                + (result.feeds.count == 1 ? "" : "s")
                + "; \(result.failures.count) could not be refreshed"
                + (first.isEmpty ? "." : ": \(first)")
        }
    }

    /// Import OPML subscriptions from `url`, merging by feed URL and keeping
    /// existing episodes. Returns the readable status or error sentence.
    public func importPodcastOPML(from url: URL) async -> String {
        let scoped = url.startAccessingSecurityScopedResource()
        defer {
            if scoped { url.stopAccessingSecurityScopedResource() }
        }
        do {
            let imported = try OPMLCodec.read(from: url)
            var known = Set(podcastFeeds.map { $0.feedURL.absoluteString })
            var additions: [PodcastFeed] = []
            for feed in imported
            where known.insert(feed.feedURL.absoluteString).inserted {
                additions.append(feed)
            }
            if !additions.isEmpty {
                podcastFeeds.append(contentsOf: additions)
                if let saveFailure = lastPodcastPersistFailure {
                    statusMessage = saveFailure
                    return saveFailure
                }
            }
            let message = additions.isEmpty
                ? "No new podcast feeds were imported."
                : "Imported \(additions.count) podcast feed"
                    + (additions.count == 1 ? "." : "s.")
            statusMessage = message
            return message
        } catch {
            let message = "Podcast import failed: \(error.localizedDescription)"
            statusMessage = message
            return message
        }
    }

    /// The OPML 2.0 document for the current subscriptions, or "" when there
    /// is nothing to export.
    public func exportPodcastOPML() -> String {
        guard !podcastFeeds.isEmpty else { return "" }
        return OPMLCodec.write(podcastFeeds)
    }

    /// Download and stage every subscribed episode that is not already staged
    /// or on the device. Returns how many episodes were actually staged.
    public func downloadAllNewPodcastEpisodes(
        client: PodcastFeedClient = PodcastFeedClient()
    ) async -> Int {
        guard !isSyncing, !isSyncStarting else { return 0 }
        var seenIDs = Set<String>()
        var candidates: [PodcastEpisode] = []
        for feed in podcastFeeds {
            for episode in feed.episodes {
                guard seenIDs.insert(episode.id).inserted else { continue }
                guard !downloadingEpisodeIDs.contains(episode.id),
                      !isPodcastEpisodeDownloaded(episode) else { continue }
                candidates.append(episode)
            }
        }
        guard !candidates.isEmpty else {
            statusMessage = "No new podcast episodes to download."
            return 0
        }

        var downloaded = 0
        var failed = 0
        var skipped = 0
        for episode in candidates {
            if Task.isCancelled { break }
            if isPodcastEpisodeDownloaded(episode) { continue }
            switch await downloadPodcastEpisode(episode, client: client) {
            case .staged:
                downloaded += 1
            case .failed:
                failed += 1
            case .skipped:
                skipped += 1
            }
        }
        let message: String
        if downloaded > 0 {
            var details: [String] = []
            if failed > 0 { details.append("\(failed) failed") }
            if skipped > 0 { details.append("\(skipped) skipped") }
            message = "Downloaded \(downloaded) new podcast episode"
                + (downloaded == 1 ? "" : "s")
                + (details.isEmpty ? "." : "; " + details.joined(separator: ", ") + ".")
        } else if failed > 0 {
            message = "Podcast download failed for \(failed) episode"
                + (failed == 1 ? "" : "s")
                + (skipped > 0 ? "; \(skipped) skipped." : ".")
        } else if skipped > 0 {
            message = "Podcast download skipped for \(skipped) episode"
                + (skipped == 1 ? "." : "s.")
        } else if Task.isCancelled {
            message = "Podcast download cancelled."
        } else {
            message = "No new podcast episodes to download."
        }
        statusMessage = message
        return downloaded
    }

    /// True when the episode's exact generated file name — or its legacy
    /// title-only exact name — is already among the staged or device podcast
    /// tracks. Prefix matching is deliberately gone: `Episode 1` must not
    /// match `Episode 1.5`.
    public func isPodcastEpisodeDownloaded(_ episode: PodcastEpisode) -> Bool {
        let generated = Self.foldedPathKey(
            Self.podcastEpisodeFileName(for: episode))
        let legacy = Self.foldedPathKey(
            Self.legacyPodcastEpisodeFileName(for: episode))
        func pathMatches(_ path: String) -> Bool {
            let last = Self.foldedPathKey((path as NSString).lastPathComponent)
            return last == generated || last == legacy
        }
        if stagedTracks.contains(where: {
            $0.kind == .podcasts && pathMatches($0.path)
        }) {
            return true
        }
        return deviceSnapshot.entries.contains(where: {
            $0.kind == .podcasts && pathMatches($0.path)
        })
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
    private func reloadDevice() async -> Bool {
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
    private func performReloadDevice() async -> Bool {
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
        let dirtyFieldsAtReadStart = dirtySettingsFields
        let playlistsDirtyAtReadStart = playlistsDirty
        let editGenerationAtReadStart = settingsEditGeneration
        _ = dirtyFieldsAtReadStart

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

    // MARK: - staging files

    /// Audio container extensions recognised while expanding a chosen folder.
    nonisolated private static let audioFileExtensions: Set<String> = [
        "flac", "alac", "m4a", "m4b", "mp4", "aac", "wav", "wave",
        "aif", "aiff", "aifc", "mp3", "ogg", "oga", "opus", "wma",
        "ape", "dsf", "dff",
    ]

    /// Expand local files and folders into the files `addFiles` should stage.
    /// Folders are walked recursively and filtered to audio containers (or
    /// any regular file for games/settings); hidden entries are skipped.
    nonisolated private static func expandedImportURLs(_ urls: [URL],
                                                       kind: LibraryKind) -> [URL] {
        let fm = FileManager.default
        var collected: [URL] = []
        var seen = Set<String>()

        func append(_ url: URL) {
            let key = url.standardizedFileURL.path
            if seen.insert(key).inserted {
                collected.append(url)
            }
        }

        for input in urls {
            if Task.isCancelled { break }
            let url = input.standardizedFileURL
            var isDirectory: ObjCBool = false
            guard fm.fileExists(atPath: url.path, isDirectory: &isDirectory) else {
                continue
            }
            if !isDirectory.boolValue {
                append(url)
                continue
            }
            let keys: [URLResourceKey] = [
                .isRegularFileKey, .isDirectoryKey, .isSymbolicLinkKey,
            ]
            guard let enumerator = fm.enumerator(
                at: url,
                includingPropertiesForKeys: keys,
                options: [.skipsHiddenFiles, .skipsPackageDescendants]
            ) else { continue }
            for case let item as URL in enumerator {
                if Task.isCancelled { break }
                guard let values = try? item.resourceValues(forKeys: Set(keys)),
                      values.isRegularFile == true,
                      values.isSymbolicLink != true else {
                    continue
                }
                if kind == .games || kind == .settings
                    || Self.audioFileExtensions.contains(item.pathExtension.lowercased()) {
                    append(item)
                }
            }
            if Task.isCancelled { break }
        }
        return collected.sorted {
            $0.path.localizedStandardCompare($1.path) == .orderedAscending
        }
    }

    /// Expand chosen files/folders (with security-scoped access), remember
    /// recent folders, and hand the resulting files to `addFiles`.
    public func addURLs(_ urls: [URL], kind: LibraryKind = .music) async {
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }
        guard !urls.isEmpty else { return }
        activeImports += 1
        defer { activeImports -= 1 }
        monitor.startMonitoring()

        var scopedURLs: [URL] = []
        for url in urls where url.startAccessingSecurityScopedResource() {
            scopedURLs.append(url)
        }
        defer {
            for url in scopedURLs {
                url.stopAccessingSecurityScopedResource()
            }
        }

        let fm = FileManager.default
        var folderInputs: [String] = []
        for url in urls {
            var isDirectory: ObjCBool = false
            if fm.fileExists(atPath: url.path, isDirectory: &isDirectory),
               isDirectory.boolValue {
                folderInputs.append(url.standardizedFileURL.path)
            }
        }
        if !folderInputs.isEmpty {
            var updated = recentFolders.filter { !folderInputs.contains($0) }
            for path in folderInputs.reversed() where !updated.contains(path) {
                updated.insert(path, at: 0)
            }
            if updated.count > 12 { updated = Array(updated.prefix(12)) }
            if updated != recentFolders { recentFolders = updated }
        }

        statusMessage = "Scanning for audio files…"
        // Directory enumeration is filesystem work: keep it off the main actor
        // while the security-scoped access started above stays held. The
        // detached task is cancelled with this call so a huge folder walk can
        // stop promptly.
        let expansionTask = Task.detached(priority: .utility) {
            Self.expandedImportURLs(urls, kind: kind)
        }
        let expanded = await withTaskCancellationHandler(operation: {
            await expansionTask.value
        }, onCancel: {
            expansionTask.cancel()
        })
        if Task.isCancelled {
            statusMessage = "Import cancelled."
            return
        }
        guard !expanded.isEmpty else {
            statusMessage = "No audio files were found."
            return
        }
        statusMessage = "Adding \(expanded.count) file"
            + (expanded.count == 1 ? "…" : "s…")
        await addFiles(urls: expanded, kind: kind)
    }

    /// Add Mac files to the staged library and recompute the plan.
    ///
    /// The path is placed under the folder for `kind` because the device infers
    /// its kinds from those prefixes (`Music/`, `Podcasts/`, `Audiobooks/`,
    /// `Games/`). The bytes, format, rate and depth come from the file itself; a
    /// file whose hash cannot be read is left out rather than given an identity
    /// that would make it compare equal to something else. Returns how many
    /// files were actually staged.
    @discardableResult
    public func addFiles(urls: [URL], kind: LibraryKind = .music) async -> Int {
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return 0
        }
        guard !urls.isEmpty else { return 0 }
        activeImports += 1
        defer { activeImports -= 1 }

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
            if Task.isCancelled { break }
            // A second import can finish while inspection awaits the file.
            if !stagedContentHashes.insert(facts.hash).inserted {
                skipped += 1
                continue
            }

            let path = destinationPath(for: url, kind: kind,
                                       hash: facts.hash,
                                       format: facts.format,
                                       sampleRate: facts.sampleRate)
            let track = Track(contentHash: facts.hash,
                              path: path,
                              bytes: facts.bytes,
                              format: facts.format,
                              sampleRate: facts.sampleRate,
                              bitDepth: facts.bitDepth,
                              kind: kind)
            stagedTracks.append(track)
            stagedFiles[facts.hash] = url
            stagedChannels[facts.hash] = facts.channels
            if let preparation = prepareLyrics(for: url) {
                stagedLyrics[facts.hash] = preparation
            }
            added += 1
        }

        recomputePlan()

        if Task.isCancelled {
            statusMessage = "Import cancelled. Kept \(added) added files."
        } else if added > 0 && skipped > 0 {
            statusMessage = "Added \(added); skipped \(skipped)."
        } else if added > 0 {
            statusMessage = added == 1 ? "Added 1 file." : "Added \(added) files."
        } else if skipped > 0 {
            statusMessage = "No files were added."
        }
        return added
    }

    // MARK: - batch artwork and lyrics lookup

    /// Fetch missing cover art for every staged and device track with no
    /// local art, grouping by album through `ArtworkBatchService`. Network
    /// access only happens when `metadataLookupEnabled` is on; cached album
    /// covers are reused either way.
    public func fetchMissingArtwork() async {
        guard !isFetchingArtwork else { return }
        guard !isSyncing, !isSyncStarting else {
            artworkStatusMessage = "Wait for the current sync to finish."
            return
        }
        let tracks = libraryTracks
        guard !tracks.isEmpty else {
            artworkStatusMessage = "No tracks to look up."
            return
        }

        isFetchingArtwork = true
        artworkStatusMessage = nil
        artworkBatchProgress = nil
        artworkCancellationLock.withLock { $0 = false }
        defer {
            isFetchingArtwork = false
            artworkFetchTask = nil
        }

        let deviceRoot = monitor.connectedDevice?.mountURL
        var indexByPath: [String: DenPodIndexTrack] = [:]
        var indexByHash: [ContentHash: DenPodIndexTrack] = [:]
        if let deviceRoot {
            let indexURL = deviceRoot.appendingPathComponent(DenPodIndexWriter.fileName)
            let records = await Task.detached(priority: .utility) {
                (try? DenPodIndexWriter.readTracks(at: indexURL)) ?? []
            }.value
            for record in records {
                indexByPath[SyncPlanner.foldedDevicePath(record.path)] = record
                indexByHash[record.contentHash] = record
            }
        }

        var artworkTracks: [ArtworkTrack] = []
        artworkTracks.reserveCapacity(tracks.count)
        for track in tracks {
            if Task.isCancelled || artworkCancellationLock.withLock({ $0 }) {
                artworkStatusMessage = "Cover fetch cancelled."
                return
            }
            let fileURL: URL?
            if let staged = stagedFiles[track.contentHash] {
                fileURL = staged
            } else if let deviceRoot {
                let candidate = deviceRoot.appendingPathComponent(track.path)
                fileURL = FileManager.default.fileExists(atPath: candidate.path)
                    ? candidate : nil
            } else {
                fileURL = nil
            }

            var title = ""
            var artist = ""
            var album = ""
            var hasLocalCover = false
            if let fileURL {
                let facts = await AudioInspection.indexFacts(for: fileURL)
                title = facts.title
                artist = facts.artist
                album = facts.album
                hasLocalCover = await CoverArt.imageData(for: fileURL) != nil
            }
            if title.isEmpty && artist.isEmpty && album.isEmpty {
                let fallback = indexByPath[SyncPlanner.foldedDevicePath(track.path)]
                    ?? indexByHash[track.contentHash]
                if let fallback {
                    title = fallback.title
                    artist = fallback.artist
                    album = fallback.album
                }
            }
            artworkTracks.append(ArtworkTrack(
                contentHash: track.contentHash,
                artist: artist,
                album: album,
                title: title,
                hasLocalCover: hasLocalCover))
        }

        if Task.isCancelled || artworkCancellationLock.withLock({ $0 }) {
            artworkStatusMessage = "Cover fetch cancelled."
            return
        }

        let service = ArtworkBatchService(
            cache: editorialCache,
            metadataLookupEnabled: metadataLookupEnabled,
            transport: artworkTransport ?? URLSessionHTTPTransport())
        let progressHandler: @Sendable (ArtworkBatchProgress) -> Void = { [weak self] progress in
            Task { @MainActor [weak self] in
                guard let self, self.isFetchingArtwork else { return }
                if let current = self.artworkBatchProgress,
                   progress.completedAlbums < current.completedAlbums {
                    return
                }
                self.artworkBatchProgress = progress
            }
        }
        let task = Task {
            await service.fetchMissingCovers(for: artworkTracks,
                                             progress: progressHandler)
        }
        artworkFetchTask = task
        let result = await withTaskCancellationHandler(operation: {
            await task.value
        }, onCancel: {
            task.cancel()
        })

        for (hash, data) in result.coversByTrack {
            fetchedCovers[hash] = data
        }
        let wasCancelled = result.wasCancelled
            || artworkCancellationLock.withLock { $0 }
        // Three distinct facts: albums fetched over the network, albums read
        // from the cache, and unique tracks that ended up with cover bytes.
        // Counting coversByTrack as "fetched" claimed cached art was fetched.
        let resolvedTrackCount = result.coversByTrack.count
        let fetchedAlbumCount = result.fetchedAlbumCount
        let cachedAlbumCount = result.cachedAlbumCount
        if wasCancelled {
            artworkStatusMessage = resolvedTrackCount > 0
                ? "Cover fetch cancelled; \(resolvedTrackCount) cover"
                    + (resolvedTrackCount == 1 ? " found." : "s found.")
                : "Cover fetch cancelled."
        } else if resolvedTrackCount == 0 && fetchedAlbumCount == 0
                    && cachedAlbumCount == 0 && result.failures.isEmpty {
            artworkStatusMessage = result.skippedTrackCount > 0
                ? "Every track already has local cover art."
                : "No cover art was found."
        } else {
            var parts: [String] = []
            if fetchedAlbumCount > 0 {
                parts.append("Fetched cover art for \(fetchedAlbumCount) album"
                    + (fetchedAlbumCount == 1 ? "." : "s."))
            }
            if cachedAlbumCount > 0 {
                parts.append("Loaded cached cover art for \(cachedAlbumCount) album"
                    + (cachedAlbumCount == 1 ? "." : "s."))
            }
            if resolvedTrackCount > 0 {
                parts.append("Cover art available for \(resolvedTrackCount) track"
                    + (resolvedTrackCount == 1 ? "." : "s."))
            }
            if !result.failures.isEmpty {
                parts.append("\(result.failures.count) album"
                    + (result.failures.count == 1 ? " could not be looked up." : "s could not be looked up.")
                    + (result.failures.first.map { " \($0.message)" } ?? ""))
            }
            artworkStatusMessage = parts.isEmpty
                ? "No cover art was found." : parts.joined(separator: " ")
        }
    }

    /// Stop a running batch artwork fetch before the next album group. The
    /// fetch task finishes with a cancelled status and keeps covers already
    /// resolved.
    public func cancelArtworkFetch() {
        artworkCancellationLock.withLock { $0 = true }
        artworkFetchTask?.cancel()
    }

    /// Fetch timed lyrics for staged tracks through LRCLIB only when
    /// `lyricsLookupEnabled` is on and only on this explicit user action.
    /// Metadata lookup never enables lyrics network access. Returns how many
    /// tracks gained a timed lyrics supply; device-only tracks are ignored.
    public func fetchLyrics(for tracks: [Track]) async -> Int {
        await fetchLyricsInternal(for: tracks, updateStatus: true)
    }

    private func fetchLyricsInternal(for tracks: [Track],
                                     updateStatus: Bool) async -> Int {
        guard !isFetchingLyrics, !isSyncing, !isSyncStarting else { return 0 }
        guard lyricsLookupEnabled else {
            if updateStatus {
                statusMessage = LyricsLookupError.disabled.errorDescription
                    ?? "Online lyrics lookup is turned off."
            }
            return 0
        }

        var targets: [Track] = []
        var seen = Set<ContentHash>()
        for track in tracks {
            let staged = stagedTracks.first(where: {
                $0.contentHash == track.contentHash
            }) ?? (isStaged(track)
                ? stagedTracks.first(where: {
                    Self.foldedPathKey($0.path) == Self.foldedPathKey(track.path)
                })
                : nil)
            guard let staged, seen.insert(staged.contentHash).inserted else { continue }
            targets.append(staged)
        }
        guard !targets.isEmpty else {
            if updateStatus { statusMessage = "No staged tracks to fetch lyrics for." }
            return 0
        }

        isFetchingLyrics = true
        defer { isFetchingLyrics = false }

        let client = LyricsLookupClient(
            isEnabled: true,
            transport: lyricsLookupTransport ?? URLSessionHTTPTransport())
        var fetched = 0
        var failed = 0
        var noTimed = 0
        var skippedExisting = 0
        var cancelled = false

        for track in targets {
            if Task.isCancelled {
                cancelled = true
                break
            }
            if stagedLyrics[track.contentHash]?.supply != nil {
                skippedExisting += 1
                continue
            }
            guard let file = stagedFiles[track.contentHash] else {
                failed += 1
                continue
            }
            let facts = await AudioInspection.indexFacts(for: file)
            let title = facts.title.trimmingCharacters(in: .whitespacesAndNewlines)
            let rawArtist = facts.artist.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                ? facts.displayArtist : facts.artist
            let artist = rawArtist.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !title.isEmpty, !artist.isEmpty else {
                failed += 1
                continue
            }
            let album = facts.album.trimmingCharacters(in: .whitespacesAndNewlines)
            let durationSeconds: Int? = facts.durationMilliseconds > 0
                ? Int((facts.durationMilliseconds + 500) / 1000) : nil
            do {
                if let record = try await client.fetchLyrics(
                    title: title, artist: artist,
                    album: album.isEmpty ? nil : album,
                    durationSeconds: durationSeconds) {
                    if let prepared = record.preparedSyncedLyrics {
                        stagedLyrics[track.contentHash] = prepared
                        fetched += 1
                    } else if record.hasLyrics || record.instrumental {
                        // The device only shows timed lyrics. A plain-only or
                        // untimed record is "no timed lyrics" — carry the
                        // warning and never stage a fake or failed supply.
                        if let existing = stagedLyrics[track.contentHash] {
                            if !existing.warnings.contains(.noTimedLines) {
                                stagedLyrics[track.contentHash] =
                                    LyricsPreparation(
                                        normalizedData: existing.normalizedData,
                                        warnings: existing.warnings + [.noTimedLines])
                            }
                        } else {
                            stagedLyrics[track.contentHash] = LyricsPreparation(
                                normalizedData: nil, warnings: [.noTimedLines])
                        }
                        noTimed += 1
                    } else {
                        failed += 1
                    }
                } else {
                    failed += 1
                }
            } catch is CancellationError {
                cancelled = true
                break
            } catch {
                if Task.isCancelled {
                    cancelled = true
                    break
                }
                failed += 1
            }
        }

        if fetched > 0 || noTimed > 0 {
            recomputePlan()
        }
        if updateStatus {
            if cancelled {
                statusMessage = fetched > 0
                    ? "Lyrics fetch cancelled after \(fetched) track"
                        + (fetched == 1 ? "." : "s.")
                    : "Lyrics fetch cancelled."
            } else if fetched > 0 {
                var details: [String] = []
                if failed > 0 { details.append("\(failed) could not be fetched") }
                if noTimed > 0 { details.append("\(noTimed) had no timed lyrics") }
                statusMessage = "Fetched lyrics for \(fetched) track"
                    + (fetched == 1 ? "" : "s")
                    + (details.isEmpty ? "." : "; " + details.joined(separator: ", ") + ".")
            } else if skippedExisting == targets.count {
                statusMessage = "Lyrics are already prepared for the selected tracks."
            } else if failed > 0 {
                statusMessage = "Lyrics lookup failed for \(failed) track"
                    + (failed == 1 ? "" : "s")
                    + (noTimed > 0 ? "; \(noTimed) had no timed lyrics." : ".")
            } else if noTimed > 0 {
                statusMessage = noTimed == 1
                    ? "No timed lyrics were found for that track."
                    : "No timed lyrics were found for those tracks."
            } else {
                statusMessage = "No synced lyrics were found."
            }
        }
        return fetched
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
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }

        stagedContentHashes.remove(id)
        stagedTracks.removeAll { $0.contentHash == id }
        stagedFiles.removeValue(forKey: id)
        stagedChannels.removeValue(forKey: id)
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
            lyricsByTrack: stagedLyrics.compactMapValues(\.supply),
            removeDeviceHashes: [],
            removeDevicePaths: activePendingDeviceRemovalPaths)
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
    private func prunePendingDeviceRemovals() {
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
            syncProgress = 0
            defer { isSyncing = false }
            // Settings go to the captured mount while the index write reads
            // the currently connected device: recheck and pin both to the
            // reported identity this sync began for, so a change between
            // the two writes cannot split one sync across two identities
            // (same-ID replug limitation as at the sweep recheck).
            guard monitor.connectedDevice?.id == device.id else {
                statusMessage = "Sync stopped: the connected DenPod changed "
                    + "before settings were written." + refusalNote
                return
            }
            var failures: [String] = []
            if settingsAndPlaylistsDirty {
                let note = await writeSettingsAndPlaylists(to: device.mountURL)
                if !note.isEmpty { failures.append(note) }
            }
            let indexResult = await writeDeviceIndexChecked(
                expectedDeviceID: device.id)
            if !indexResult.ok { failures.append(indexResult.note) }

            if isCancellingSync && failures.isEmpty {
                statusMessage = "Sonic DNA analysis cancelled." + indexResult.note
            } else if failures.isEmpty {
                statusMessage = (settingsAndPlaylistsDirty
                    ? "Settings and playlists synced."
                    : "Device index written.") + indexResult.note + refusalNote
            } else {
                statusMessage = "Sync failed:" + failures.joined() + refusalNote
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
            sources[track.contentHash] = TranscodeSource(
                file: file, track: track,
                channels: stagedChannels[track.contentHash] ?? 2)
            if let supply = stagedLyrics[track.contentHash]?.supply,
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
        syncProgress = 0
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
            syncProgress = total > 0
                ? min(1.0, Double(finished) / Double(total)) : 1.0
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
            // The tracks landed (or not) but the index did not: the run is a
            // failure, however the transfers went, because the device boots
            // from that file (§9.9).
            statusMessage = "Sync failed." + indexResult.note + configNote + scrobbleNote + refusalNote
        } else if !lastFailures.isEmpty {
            statusMessage = (lastFailures.count == 1
                ? "1 file could not be transferred."
                : "\(lastFailures.count) files could not be transferred.")
                + extraNotes
        } else {
            syncProgress = 1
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
            // The index-only path can backfill Sonic DNA for existing music.
            isSyncStarting = true
            isSyncing = true
            syncProgress = 0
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
            // record from the same read.
            let indexResult = await writeDeviceIndexChecked(
                expectedDeviceID: expectedDeviceID)
            let refusalNote = Self.refusalNote(for: currentPlan?.refusals ?? [])
            let summary = isCancellingSync ? "Sonic DNA analysis cancelled."
                : "Everything is already on the device."
            statusMessage = indexResult.ok
                ? summary + indexResult.note + refusalNote
                : "Sync failed." + indexResult.note + refusalNote
            return
        }
        // Pending transfers go through `startSync()`'s own gate, claimed by
        // its first synchronous steps before its first await — no window
        // opens between the guards above and that claim.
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
        await writeDeviceIndexChecked(analyseAudio: false).note
    }

    /// Write the index and `device.json`, reporting success separately from
    /// the sentence: a failed index write is a failed sync (§9.9), never a
    /// "Sync complete" with a footnote.
    /// `expectedDeviceID` pins the write to the reported identity a sync
    /// began for: with it set, an identity change during the record-building
    /// awaits below refuses the write instead of landing this sync's index
    /// (built from the captured device's snapshot and session state) on the
    /// newly mounted device at the reused mount path. Callers that have just
    /// read the currently connected device (the resume path) pass nil.
    /// Limitation: the identity is the BSD disk name or mount path, both
    /// reusable — a same-ID replug is not detected here; full mount identity
    /// is a separate task.
    private func writeDeviceIndexChecked(
        expectedDeviceID: String? = nil, analyseAudio: Bool = true
    ) async -> (note: String, ok: Bool) {
        guard let device = monitor.connectedDevice else {
            return (" The device index could not be written: the DenPod is "
                + "not connected.", false)
        }
        if let expectedDeviceID, device.id != expectedDeviceID {
            return (" The device index could not be written: the connected "
                + "DenPod changed during the sync.", false)
        }
        // The snapshot gate, at the write itself: an index built from the
        // not-yet-loaded empty snapshot would erase every record on the
        // volume, so refuse here even if a caller reached us ungated.
        guard isSnapshotLoaded else {
            return (" The device index could not be written: the DenPod has "
                + "not been read yet.", false)
        }
        let indexURL = device.mountURL
            .appendingPathComponent(DenPodIndexWriter.fileName)

        let previous = (try? DenPodIndexWriter.readTracks(at: indexURL)) ?? []
        // Keyed by folded path: a record written before paths were spelled
        // NFD, or under another case, is still this entry's record. The
        // hash checks below decide whether it may be reused.
        var previousByPath: [String: DenPodIndexTrack] = [:]
        for record in previous {
            previousByPath[Self.foldedPathKey(record.path)] = record
        }

        var stagedByPath: [String: Track] = [:]
        var stagedBySourceHash: [ContentHash: Track] = [:]
        for track in stagedTracks {
            stagedByPath[Self.foldedPathKey(track.path)] = track
            stagedBySourceHash[track.contentHash] = track
        }

        var records: [DenPodIndexTrack] = []
        var covers: [(hash64: UInt64, source: URL?, fallbackData: Data?)] = []
        records.reserveCapacity(deviceSnapshot.entries.count)

        for entry in deviceSnapshot.entries {
            // Hash-verified reuse, both ways:
            //
            //  * Staged metadata is reused only when the entry's effective
            //    source hash is the staged track's own hash — the entry's
            //    `sourceHash`, corrected through `sourceHashByDeviceHash`
            //    for a file this session wrote reduced/converted (whose
            //    device bytes hash differently), or the path-staged track
            //    whose hash the entry carries. A same-path file with
            //    different content keeps the staged tags out of its record.
            //  * A previous index record is reused only when its stored
            //    low hash still matches the bytes at the path now
            //    (`deviceFileHashByPath` first, else the entry's hash) —
            //    a file replaced behind our back does not inherit the old
            //    record's artist and title.
            let deviceFileHash = deviceFileHashByPath[entry.path]
            let effectiveSourceHash = deviceFileHash
                .flatMap { sourceHashByDeviceHash[$0] } ?? entry.sourceHash
            let stagedTrack = stagedBySourceHash[effectiveSourceHash]
                ?? stagedByPath[Self.foldedPathKey(entry.path)]
            let stagedHashMatches = stagedTrack.map {
                effectiveSourceHash == $0.contentHash || entry.sourceHash == $0.contentHash
            } ?? false
            let record: DenPodIndexTrack
            var sourceURL: URL? = nil
            var matchedStagedHash: ContentHash? = nil
            if let track = stagedTrack, stagedHashMatches {
                record = await indexTrack(for: track, entry: entry,
                                          mountURL: device.mountURL)
                sourceURL = stagedFiles[track.contentHash]
                matchedStagedHash = track.contentHash
            } else if let kept = previousByPath[Self.foldedPathKey(entry.path)],
                      kept.contentHashLow
                          == (deviceFileHashByPath[entry.path] ?? entry.sourceHash)
                              .contentHashLow {
                record = kept
            } else {
                record = await unknownIndexTrack(
                    for: entry, mountURL: device.mountURL)
            }
            records.append(record)

            // §9.10's covers are named by the record's own hash, so the cover
            // written is the one the device will look up from the record it
            // was just given. Cache fallbacks cover both staged and
            // device-only entries, including a cover persisted by a previous
            // session in the editorial cache.
            var lookupHashes: [ContentHash] = []
            if let matchedStagedHash { lookupHashes.append(matchedStagedHash) }
            lookupHashes.append(effectiveSourceHash)
            lookupHashes.append(entry.sourceHash)
            if let deviceFileHash { lookupHashes.append(deviceFileHash) }
            var fallbackData: Data? = nil
            for hash in lookupHashes {
                if let cached = fetchedCovers[hash] {
                    fallbackData = cached
                    break
                }
                if let cached = cachedArtwork(for: hash) {
                    fallbackData = cached
                    break
                }
            }
            if sourceURL != nil || fallbackData != nil {
                covers.append((record.contentHashLow, sourceURL, fallbackData))
            }
        }

        // Never overwrite a non-empty index with zero records from a
        // snapshot that was not read cleanly. The gate above refuses an
        // index from a snapshot that was never loaded; this is the same
        // guard at the write itself for the case that reaches here with
        // an empty snapshot anyway (a settings-only sync racing a re-read,
        // a snapshot that read no entries from a volume the previous
        // index plainly holds tracks from, because its read failed): the
        // previous index stays on the volume and the run reports the
        // failure, rather than the device booting to an empty library.
        // A CLEAN empty read is the opposite fact — the device really is
        // empty — and repairing its index down to zero records is allowed.
        guard !records.isEmpty || previous.isEmpty
                || deviceSnapshot.readWasClean else {
            return (" The device index could not be written: the DenPod "
                + "has not been read yet.", false)
        }

        // The record loop above awaited per entry; recheck the pinned
        // device immediately before anything is written.
        if let expectedDeviceID,
           monitor.connectedDevice?.id != expectedDeviceID {
            return (" The device index could not be written: the connected "
                + "DenPod changed during the sync.", false)
        }

        do {
            let summary = try await Task.detached(priority: .utility) {
                try DenPodIndexWriter.write(records, to: indexURL)
            }.value
            let coverNote = await writeCovers(covers, to: device.mountURL)
            let sonicNote = analyseAudio
                ? await writeProfiles(records, mount: device.mountURL, deviceID: device.id) : ""
            guard monitor.connectedDevice?.id == device.id else {
                return (" The connected DenPod changed during analysis.", false)
            }
            // `.denpod/device.json` keeps the connected device's own
            // version report; only an unknown board may fall back to the
            // active manifest. Fields the new record does not know are
            // preserved by the merge.
            try writeDeviceJSON(for: device)
            let linerNotesSynced = syncPersonalLinerNotes(
                to: device.mountURL, store: personalLinerNotesStore)
            let linerNoteNote = linerNotesSynced > 0
                ? " Personal liner notes synced for \(linerNotesSynced) tracks."
                : ""
            return (" Index written: \(summary.records) record"
                + (summary.records == 1 ? "" : "s")
                + ", \(summary.bytes) bytes." + coverNote + sonicNote
                + linerNoteNote, true)
        } catch {
            return (" The device index could not be written: "
                + error.localizedDescription, false)
        }
    }

    /// Write `.denpod/device.json` for the connected device. Versions come
    /// only from the device's own report: a manifest describes what an
    /// installation could write, not what is running, and must never replace
    /// a newer report with a stale feed or stamp an update before it lands.
    /// Verified installation paths write their manifest versions explicitly
    /// after read-back. The board is the device's own reported board when it
    /// knows one, else the verified manifest's board, else the fallback board
    /// `1` — never the `0` a missing file used to report.
    private func writeDeviceJSON(for device: ConnectedDevice) throws {
        let manifest = activeManifest
        let versionText = nonzeroVersionText(device.version)
        let bootloaderText = nonzeroVersionText(device.bootloaderVersion)
        let boardID: UInt32? = {
            if device.boardID != 0 {
                return device.boardID
            }
            if let manifestBoard = manifest?.boardID, manifestBoard != 0 {
                return manifestBoard
            }
            return 1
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
        // A pushed settings file is always strictly newer than the last one
        // written (and never timestamp 0), even if it is written twice in
        // the same second or the dirty mark is older than the device's own
        // timestamp — the device picks the newer of its JSON and binary by
        // this number, so a stale one would silently lose.
        advanceSettingsTimestamp()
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
        dirtySettingsFields = []
        playlistsDirty = false
        playlistDirtyDeviceID = nil
        settingsAndPlaylistsDirty = false
        return ""
    }

    /// Reuse a local copy only for identical bytes. A converted file must
    /// be analysed in its delivered form, even when the tags are unchanged.
    /// After every profile is written, each track's `.sim` sidecar is built
    /// from the full set so the device's "Find Similar" has neighbours to
    /// name.
    private func writeProfiles(_ tracks: [DenPodIndexTrack], mount: URL,
                               deviceID: String) async -> String {
        var seen = Set<UInt64>()
        var failed = 0
        var written = 0
        var allProfiles: [SonicDNA] = []
        let cancelLock = syncCancellationLock
        let cancelled: @Sendable () -> Bool = { cancelLock.withLock { $0 } }
        for (index, track) in tracks.enumerated() {
            if isCancellingSync || Task.isCancelled || monitor.connectedDevice?.id != deviceID { break }
            let hash = track.contentHashLow
            guard seen.insert(hash).inserted else { continue }
            let local = stagedFiles[track.contentHash]
            syncProgress = Double(index) / Double(tracks.count)
            statusMessage = "Sonic DNA · " + String(index + 1) + " of " + String(tracks.count)
            let profile = Task.detached(priority: .utility) { () -> SonicDNA? in
                if let cached = SonicDNA.cached(hash: hash, mount: mount) {
                    return cached
                }
                let deviceFile = mount.appendingPathComponent(track.path).standardizedFileURL
                    .resolvingSymlinksInPath()
                guard deviceFile.path.hasPrefix(mount.resolvingSymlinksInPath().path + "/") else {
                    throw CocoaError(.fileReadNoPermission)
                }
                if let local, FileManager.default.isReadableFile(atPath: local.path),
                   (try? ContentHash.of(fileAt: local)) == track.contentHash {
                    return try SonicDNA.analyse(local, hash: hash, cancelled: cancelled)
                }
                return try SonicDNA.analyse(deviceFile, hash: hash, cancelled: cancelled)
            }
            do {
                guard let result = try await profile.value else { continue }
                allProfiles.append(result)
                guard monitor.connectedDevice?.id == deviceID, !isCancellingSync else { break }
                if SonicDNA.cached(hash: hash, mount: mount) == nil {
                    try await Task.detached(priority: .utility) {
                        try result.write(to: mount)
                    }.value
                    written += 1
                }
            } catch is CancellationError {
                break
            } catch {
                failed += 1
            }
        }

        // Build and write the `.sim` match sidecars now that every profile
        // is known. Only when at least two profiles exist does "Find
        // Similar" have anything to compare.
        var linksWritten = 0
        if !isCancellingSync, !Task.isCancelled,
           monitor.connectedDevice?.id == deviceID, allProfiles.count >= 2 {
            for profile in allProfiles {
                if isCancellingSync || Task.isCancelled
                    || monitor.connectedDevice?.id != deviceID { break }
                let built = SonicDNAMatches.build(for: profile, in: allProfiles)
                guard SonicDNAMatches.cached(hash: profile.hash, mount: mount) != built
                else { continue }
                do {
                    try await Task.detached(priority: .utility) {
                        try built.write(to: mount)
                    }.value
                    linksWritten += 1
                } catch is CancellationError {
                    break
                } catch {
                    // A `.sim` that cannot be written is not a sync failure:
                    // the `.dna` profiles are already on the volume.
                }
            }
        }

        // Write `.denpod/mood-compass.bin` from the same fingerprints once at
        // least two are available so the device's compass has a table.
        var moodCount = 0
        if !isCancellingSync, !Task.isCancelled,
           monitor.connectedDevice?.id == deviceID, allProfiles.count >= 2 {
            let profilesForCompass = allProfiles
            moodCount = (try? await Task.detached(priority: .utility) {
                try CompanionStore.writeMoodCompassTable(
                    for: profilesForCompass, to: mount)
            }.value) ?? 0
        }

        var note = written > 0 ? " Sonic DNA analysed " + String(written) + " tracks." : ""
        if failed > 0 { note += " Sonic DNA unavailable for " + String(failed) + " tracks." }
        if linksWritten > 0 {
            note += " Sonic DNA match links written for "
                + String(linksWritten) + " tracks."
        }
        if moodCount > 0 {
            note += " Mood compass written for "
                + String(moodCount) + " tracks."
        }
        return note
    }

    /// Build the compact mood-compass table from Sonic DNA fingerprints and
    /// write it to `<mount>/.denpod/mood-compass.bin`. Returns the number of
    /// tracks in the table, or 0 when fewer than two distinct profiles exist
    /// (the compass has nothing to compare). Duplicate profile hashes are
    /// considered once.
    @discardableResult
    internal nonisolated static func writeMoodCompassTable(
        for profiles: [SonicDNA],
        to mount: URL
    ) throws -> Int {
        var seen = Set<UInt64>()
        var entries: [MoodEntry] = []
        for profile in profiles where seen.insert(profile.hash).inserted {
            entries.append(MoodEntry(
                hash: profile.hash,
                coordinate: MoodCompass.map(profile)))
        }
        guard entries.count >= 2 else { return 0 }
        let table = MoodCompassTable(entries: entries)
        if MoodCompassTable.load(from: mount) != table {
            try table.write(to: mount)
        }
        return entries.count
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
            facts = IndexFacts(title: "", artist: "", albumArtist: "", album: "",
                               year: 0, track: 0, disc: 0,
                               durationMilliseconds: 0)
        }

        // The codec actually on the device wins over the Mac source and
        // over the blanket toggle: a `.m4a` written as ALAC in an earlier
        // session must not be labelled AAC-LC just because the toggle is
        // on now. `actualFormat` is the device file's own format
        // description; nil (unreadable in a pure unit test) falls back to
        // the extension/source rules in `resolvedIndexFormat`.
        let deviceURL = mountURL.appendingPathComponent(entry.path)
        let inspectedDeviceFormat = await AudioInspection.actualFormat(
            for: deviceURL)
        let format = Self.resolvedIndexFormat(
            for: track, entryPath: entry.path,
            blanketAAC320: convertAllToAAC320,
            deviceFormat: inspectedDeviceFormat)
        let deviceHash = deviceFileHashByPath[entry.path] ?? track.contentHash

        var bitrate: UInt16 = 0
        if facts.durationMilliseconds > 0 {
            let bitsPerSecond = Double(entry.bytes) * 8 * 1000
                / Double(facts.durationMilliseconds)
            bitrate = UInt16(clamping: Int((bitsPerSecond / 1000).rounded()))
        }

        let seekAnchors: [UInt64]?
        if format == .mp3 {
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
                                artist: facts.displayArtist,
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
    /// The format for a device file with no staged/previous metadata: the
    /// codec inspected from the mounted file itself when that is available
    /// (ALAC in an `.m4a` stays ALAC), else the extension's format.
    internal static func unknownIndexFormat(
        entryPath: String,
        deviceFormat: AudioFormat?
    ) -> AudioFormat {
        if let deviceFormat, deviceFormat != .unknown {
            return deviceFormat
        }
        return AudioInspection.format(
            forExtension: (entryPath as NSString).pathExtension)
    }

    private func unknownIndexTrack(for entry: DeviceEntry,
                                   mountURL: URL) async -> DenPodIndexTrack {
        let deviceHash = deviceFileHashByPath[entry.path] ?? entry.sourceHash
        let deviceURL = mountURL.appendingPathComponent(entry.path)
        let inspected = await AudioInspection.actualFormat(for: deviceURL)
        let format = Self.unknownIndexFormat(entryPath: entry.path,
                                             deviceFormat: inspected)
        let seekAnchors: [UInt64]? = format == .mp3
            ? MP3SeekTableBuilder.anchors(at: deviceURL)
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
        // The bundled manifest is refreshed alongside whichever manifest
        // becomes active, so bundled-artifact verification always has the
        // manifest matching this build even when an online feed differs.
        let loadedBundled = await Task.detached(priority: .utility) {
            Self.loadBundledManifest()
        }.value
        bundledManifest = loadedBundled

        // A DFU device has no volume and reports no board or versions: there
        // is nothing to decide against a release, and running the decision
        // with a fabricated board 0 would only manufacture a fake
        // `.refused(.wrongBoard)`. The Bootloader DFU card handles DFU
        // directly from the manifest populated below.
        let isDFUWithoutVolume = monitor.connectedDevice == nil
            && monitor.attachedDevice?.isDFU == true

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
        // HTTPS only: the feed names code that runs on the device, so a
        // plaintext URL is refused here and in `UpdateFeedClient` rather
        // than fetched. A refused feed falls back to the bundled manifest
        // below, exactly like an unreachable one.
        if !trimmedFeedURL.isEmpty,
           let feedURL = URL(string: trimmedFeedURL),
           feedURL.scheme?.lowercased() == "https" {
            fetchedManifest = try? await UpdateFeedClient().fetchManifest(from: feedURL)
        }

        let manifest: UpdateManifest?
        if let fetchedManifest {
            manifest = fetchedManifest
        } else if let provider = releaseManifestProvider,
                  let provided = await provider() {
            manifest = provided
        } else {
            let loaded = await Task.detached(priority: .utility) {
                ReleaseFeed.load()
            }.value
            if let loaded {
                manifest = loaded
            } else if isDFUWithoutVolume {
                // No fabricated local fallback for a DFU device: the bundled
                // manifest, when one is loadable, is the release it flashes.
                manifest = bundledManifest
            } else {
                manifest = ReleaseFeed.localFallback(
                    boardID: boardID,
                    bootloaderVersion: bootloaderVersion,
                    firmwareVersion: firmwareVersion)
            }
        }

        if isDFUWithoutVolume {
            activeManifest = manifest
            availableUpdate = nil
            statusMessage = "The DenPod is in DFU/Recovery mode; "
                + "flash the bootloader from Updates & Repair."
            return
        }

        guard let manifest else {
            activeManifest = nil
            availableUpdate = nil
            return
        }
        activeManifest = manifest

        // A fresh volume with no `.denpod/device.json` yet reports board 0.
        // That is "unknown", not "wrong board": evaluate it against the
        // release's own board (1) so a fresh device is never falsely
        // refused as `.wrongBoard`.
        let effectiveBoardID = (boardID == 0 && monitor.connectedDevice != nil)
            ? manifest.boardID : boardID

        let state = DeviceUpdateState(boardID: effectiveBoardID,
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

    /// The format an index record must carry for a device file.
    ///
    /// The codec inspected from the file on the device (`deviceFormat`,
    /// from its own format description) is the truth the index describes
    /// and wins over everything else: an `.m4a`/`.m4b`/`.mp4` holding ALAC
    /// is ALAC even when the blanket switch has since been turned on.
    /// Only when no inspection is available (a pure unit test, an
    /// unreadable file) does the older inference apply: a blanket AAC 320
    /// conversion lands in `.m4a`, so with the switch on and an
    /// `.m4a`/`.m4b`/`.mp4` device path the record is AAC-LC (format
    /// byte 6) even though the Mac source was decodable.
    internal static func resolvedIndexFormat(
        for track: Track,
        entryPath: String,
        blanketAAC320: Bool = false,
        deviceFormat: AudioFormat? = nil
    ) -> AudioFormat {
        if let deviceFormat, deviceFormat != .unknown {
            return deviceFormat
        }
        let ext = (entryPath as NSString).pathExtension.lowercased()
        if blanketAAC320, ext == "m4a" || ext == "m4b" || ext == "mp4" {
            return .aacLC
        }
        // The automatic counterpart of the blanket row: a non-native-rate
        // MP3 is converted to AAC-LC at sync (the planner's `.convert`),
        // so its `.m4a` device file is AAC-LC even with the switch off.
        // Without this row the fallback below would label AAC bytes MP3
        // (format byte 5) whenever the device file could not be inspected.
        if track.format == .mp3,
           !DeviceLimits.isNativePlayableRate(track.sampleRate),
           ext == "m4a" || ext == "m4b" || ext == "mp4" {
            return .aacLC
        }
        if track.format.deviceDecodable {
            return track.format
        }
        if track.format != .unknown {
            return TranscodePolicy.conversionContainer(for: track.format)
        }
        return AudioInspection.format(
            forExtension: (entryPath as NSString).pathExtension)
    }

    internal static func plannedDestinationExtension(
        for urlExtension: String,
        kind: LibraryKind,
        format: AudioFormat,
        blanketAAC320: Bool = false,
        sampleRate: UInt32 = 44_100
    ) -> String {
        // The blanket switch is on at staging time: every audio kind it
        // applies to lands as AAC `.m4a`, whatever the source extension was.
        if blanketAAC320, kind != .games, kind != .settings,
           format.deviceDecodable {
            return "m4a"
        }
        // A non-native-rate MP3 is converted to AAC-LC at sync (see
        // `Track.transformation`): its destination is `.m4a` from staging,
        // so plan item, file and index record all name the container the
        // device will actually decode. The default rate is native, so a
        // caller that did not measure one keeps the source extension.
        if kind != .games, kind != .settings, format == .mp3,
           !DeviceLimits.isNativePlayableRate(sampleRate) {
            return "m4a"
        }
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

    /// The folded spelling two destination paths collide under: decomposed
    /// (NFD, the volume's spelling) and case-folded, so a composed name and
    /// its decomposed twin, in either case, are one path here as they are
    /// on HFS+ (§9.4).
    internal static func foldedPathKey(_ path: String) -> String {
        path.decomposedStringWithCanonicalMapping.lowercased()
    }

    /// Sizes of the regular files under `<mountURL>/Covers` for
    /// `StorageBreakdown.compute(snapshot:coverFileSizes:)`. A missing or
    /// unreadable Covers directory is no cover files, never an error.
    nonisolated static func coverFileSizes(at mountURL: URL) -> [String: UInt64] {
        let covers = mountURL.appendingPathComponent("Covers", isDirectory: true)
        let keys: Set<URLResourceKey> = [
            .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
        ]
        guard let items = try? FileManager.default.contentsOfDirectory(
            at: covers, includingPropertiesForKeys: Array(keys),
            options: [.skipsHiddenFiles]) else {
            return [:]
        }
        var sizes: [String: UInt64] = [:]
        for url in items {
            guard let values = try? url.resourceValues(forKeys: keys),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize else {
                continue
            }
            sizes[url.lastPathComponent] = UInt64(max(0, size))
        }
        return sizes
    }

    private func destinationPath(for url: URL, kind: LibraryKind,
                                 hash: ContentHash,
                                 format: AudioFormat = .unknown,
                                 sampleRate: UInt32 = 44_100) -> String {
        let folder = Self.folder(for: kind)
        let base = url.deletingPathExtension().lastPathComponent
        // The blanket switch is a staging-time fact: a file staged while
        // "convert everything to AAC 320" is on lands as `.m4a` from the
        // first plan, so the plan item, the index record and the file on
        // the volume all name the AAC container.
        let extensionName = Self.plannedDestinationExtension(
            for: url.pathExtension,
            kind: kind,
            format: format,
            blanketAAC320: convertAllToAAC320,
            sampleRate: sampleRate)
        let safeBase = base.isEmpty ? "track-\(hash.hex.prefix(8))" : base
        let initialName = extensionName.isEmpty
            ? safeBase
            : "\(safeBase).\(extensionName)"

        // Cross-session dedup: a destination taken only on the device —
        // written by an earlier session, so no staged track names it —
        // collides just as much as one taken in this session. Without this
        // check the new file would be planned onto the device's path and
        // refused (or, worse, overwrite it). The one exception is the
        // device entry that already holds *this* content: its path is
        // this track's path, and renaming the staged track away from it
        // would turn a no-op held match into a pointless move.
        func taken(_ folded: String) -> Bool {
            if stagedTracks.contains(where: {
                Self.foldedPathKey($0.path) == folded
            }) { return true }
            return deviceSnapshot.entries.contains(where: { entry in
                guard Self.foldedPathKey(entry.path) == folded else {
                    return false
                }
                // The device entry holding THIS content keeps its path —
                // by its (identity-corrected) source hash, or by the raw
                // device hash through the merged identity map, which is
                // what makes cross-session dedup work for a file an
                // earlier session wrote reduced/converted.
                if entry.sourceHash == hash { return false }
                let rawDeviceHash = deviceFileHashByPath[entry.path]
                    ?? entry.sourceHash
                if sourceHashByDeviceHash[rawDeviceHash] == hash {
                    return false
                }
                return true
            })
        }

        var candidate = "\(folder)/\(initialName)"
        var counter = 2
        while taken(Self.foldedPathKey(candidate)) {
            let name = extensionName.isEmpty
                ? "\(safeBase) \(counter)"
                : "\(safeBase) \(counter).\(extensionName)"
            candidate = "\(folder)/\(name)"
            counter += 1
        }
        // HFS+ stores names decomposed, and the index paths and playlist
        // paths are built the same way, so the destination is spelled NFD:
        // a composed Mac name would otherwise name a file the volume holds
        // under its decomposed bytes.
        return candidate.decomposedStringWithCanonicalMapping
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

    // MARK: - Sonic DNA and lyrics, interactive (user-initiated only)

    /// The local Sonic DNA cache: `Application Support/DenPod/SonicDNA`.
    /// Profiles analysed on demand are stored here so "Find Similar" works
    /// without a device connected. Under XCTest this redirects into the
    /// per-test temporary root so suites never pollute each other.
    private var sonicDNACacheDirectory: URL {
        if let testRoot = testRootToCleanUp {
            return testRoot.appendingPathComponent("SonicDNA", isDirectory: true)
        }
        let support = FileManager.default.urls(
            for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        return support.appendingPathComponent("DenPod", isDirectory: true)
            .appendingPathComponent("SonicDNA", isDirectory: true)
    }

    /// The low 8 bytes of a content hash as the `.dna`/`.sim` file name
    /// carries them — the same little-endian reading `DenPodIndexTrack`
    /// uses for the record's `content_hash` field.
    private static func sonicHash(_ contentHash: ContentHash) -> UInt64 {
        let digest = DenPodIndexWriter.hexBytes(contentHash.hex)
        var value: UInt64 = 0
        for index in 0..<min(8, digest.count) {
            value |= UInt64(digest[index]) << (8 * UInt64(index))
        }
        return value
    }

    /// The local cache file for one track's Sonic DNA profile.
    private func localSonicDNAURL(for hash: UInt64) -> URL {
        sonicDNACacheDirectory.appendingPathComponent(
            String(format: "%016llx.dna", hash))
    }

    /// Read a cached `.dna` from the local cache directory.
    private func localCachedSonicDNA(hash: UInt64) -> SonicDNA? {
        let url = localSonicDNAURL(for: hash)
        guard let values = try? url.resourceValues(
                  forKeys: [.fileSizeKey, .isSymbolicLinkKey]),
              values.fileSize == 128, values.isSymbolicLink != true,
              let data = try? Data(contentsOf: url)
        else { return nil }
        return SonicDNA.decode(data, hash: hash)
    }

    /// Write a profile into the local cache, best-effort.
    private func cacheLocalSonicDNA(_ profile: SonicDNA) {
        let directory = sonicDNACacheDirectory
        try? FileManager.default.createDirectory(
            at: directory, withIntermediateDirectories: true)
        try? profile.encoded.write(
            to: localSonicDNAURL(for: profile.hash), options: .atomic)
    }

    /// The Mac file behind a track, when this session can reach it: the
    /// staged copy first, then the connected device's mounted volume.
    private func localFileURL(for track: Track) -> URL? {
        if let staged = stagedFiles[track.contentHash],
           FileManager.default.isReadableFile(atPath: staged.path) {
            return staged
        }
        guard let mount = monitor.connectedDevice?.mountURL else { return nil }
        let deviceFile = mount.appendingPathComponent(track.path)
            .standardizedFileURL.resolvingSymlinksInPath()
        guard deviceFile.path.hasPrefix(
                  mount.resolvingSymlinksInPath().path + "/"),
              FileManager.default.isReadableFile(atPath: deviceFile.path)
        else { return nil }
        return deviceFile
    }

    /// The Sonic DNA profile for one track, if one is already cached —
    /// from the connected device's `Covers/<hash>.dna` first, then the
    /// local cache. Never analyses; that is `analyseSonicDNA(for:)`.
    public func sonicDNA(for track: Track) async -> SonicDNA? {
        let hash = Self.sonicHash(track.contentHash)
        if let mount = monitor.connectedDevice?.mountURL,
           let cached = SonicDNA.cached(hash: hash, mount: mount) {
            return cached
        }
        return localCachedSonicDNA(hash: hash)
    }

    /// Analyse Sonic DNA for the given tracks on demand (user-initiated
    /// only, §7.4). Reachable local or device audio files are analysed and
    /// the resulting `.dna` profiles are stored in the local cache.
    /// Returns the profiles keyed by their UInt64 fingerprint hash.
    public func analyseSonicDNA(for tracks: [Track]) async -> [UInt64: SonicDNA] {
        var results: [UInt64: SonicDNA] = [:]
        for track in tracks {
            if Task.isCancelled { break }
            let hash = Self.sonicHash(track.contentHash)
            if let existing = await sonicDNA(for: track) {
                results[hash] = existing
                continue
            }
            guard let file = localFileURL(for: track) else { continue }
            do {
                let profile = try await Task.detached(priority: .utility) {
                    try SonicDNA.analyse(file, hash: hash)
                }.value
                cacheLocalSonicDNA(profile)
                results[hash] = profile
            } catch {
                continue
            }
        }
        return results
    }

    /// Find tracks that sound similar to the given one, ranked by
    /// similarity. Profiles come from the device's `Covers/*.dna` and the
    /// local cache across the current library; only tracks with a cached
    /// profile participate. User-initiated only (§7.4).
    public func findSimilarTracks(
        to track: Track,
        limit: Int = SonicDNAMatches.maxMatches
    ) async -> [(track: Track, similarityPercent: UInt8)] {
        guard let source = await sonicDNA(for: track) else { return [] }

        // Gather every profile we already hold for the library tracks.
        var profiles: [UInt64: SonicDNA] = [source.hash: source]
        for candidate in libraryTracks {
            if Task.isCancelled { break }
            let hash = Self.sonicHash(candidate.contentHash)
            if profiles[hash] != nil { continue }
            if let profile = await sonicDNA(for: candidate) {
                profiles[hash] = profile
            }
        }

        let all = Array(profiles.values)
        let matches = source.nearestMatches(in: all, limit: limit)

        // Map fingerprint hashes back to library tracks.
        var trackByHash: [UInt64: Track] = [:]
        for candidate in libraryTracks {
            trackByHash[Self.sonicHash(candidate.contentHash)] = candidate
        }

        return matches.compactMap { match in
            guard let matched = trackByHash[match.hash] else { return nil }
            return (track: matched, similarityPercent: match.similarityPercent)
        }
    }

    /// Save a set of tracks as a playlist in one click, using the existing
    /// playlist creation path so the result syncs like any other playlist.
    public func createSimilarPlaylist(name: String, tracks: [Track]) {
        addPlaylist(name: name, trackPaths: tracks.map(\.path))
    }

    /// Export saved personal liner notes as device sidecars beside the music:
    /// `Covers/<16-hex>.txt`, keyed by the track's low eight hash bytes.
    ///
    /// A track-specific note (`.track(contentHashHex:)`) always wins over an
    /// album note (`.album(artist:title:)`); an album note is written onto
    /// each of the album's tracks that has no track note of its own. Track
    /// notes are written from their content hash directly; album notes are
    /// matched against the mounted volume's `denpod-index` and the session's
    /// loaded index records. Returns how many sidecars were written.
    @discardableResult
    public func syncPersonalLinerNotes(
        to mount: URL,
        store: PersonalLinerNotesStore = PersonalLinerNotesStore()
    ) -> Int {
        let notes = store.allNotes()
        guard !notes.isEmpty else { return 0 }

        var trackNotesByHash: [String: PersonalLinerNote] = [:]
        var albumNotesByKey: [String: PersonalLinerNote] = [:]
        for note in notes {
            switch note.subject {
            case .track(let contentHashHex):
                let key = contentHashHex
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                    .lowercased()
                if !key.isEmpty { trackNotesByHash[key] = note }
            case .album:
                albumNotesByKey[note.subject.storageKey] = note
            }
        }

        var written = 0
        var handledHashes = Set<UInt64>()
        for (hex, note) in trackNotesByHash {
            guard let contentHash = ContentHash(hex),
                  handledHashes.insert(contentHash.contentHashLow).inserted
            else { continue }
            do {
                try store.writeDeviceSidecar(
                    forHash: contentHash.contentHashLow,
                    note: note, to: mount)
                written += 1
            } catch {
                continue
            }
        }

        guard !albumNotesByKey.isEmpty else { return written }

        var indexTracks: [DenPodIndexTrack] = []
        let indexURL = mount.appendingPathComponent(DenPodIndexWriter.fileName)
        if let mounted = try? DenPodIndexWriter.readTracks(at: indexURL) {
            indexTracks.append(contentsOf: mounted)
        }
        indexTracks.append(contentsOf: lastHistoryIndexTracks)

        for track in indexTracks {
            let low = track.contentHashLow
            guard handledHashes.insert(low).inserted else { continue }
            guard !track.album.isEmpty else { continue }
            let albumSubject = LinerNoteSubject.album(
                artist: track.artist, title: track.album)
            guard let albumNote = albumNotesByKey[albumSubject.storageKey]
            else { continue }
            do {
                try store.writeDeviceSidecar(
                    forHash: low, note: albumNote, to: mount)
                written += 1
            } catch {
                continue
            }
        }
        return written
    }

    /// Load the timed lyric lines for a track: the sidecar `.lrc` beside
    /// the local audio file or on the connected device mount, or the
    /// file's own embedded timed lyrics. Parsed without the device's
    /// 96-line cap so Companion search covers the whole song.
    public func loadLyricsLines(for track: Track) -> [LyricsLine] {
        guard let file = localFileURL(for: track) else { return [] }

        // Sidecar first (§7.5's file-first order).
        if let sidecar = DenPodLyrics.sidecarURL(forAudioURL: file),
           let data = try? Data(contentsOf: sidecar) {
            let lines = DenPodLyrics.parseTimedLines(from: data)
            if !lines.isEmpty { return lines }
        }

        // Embedded timed lyrics second.
        if let embedded = DenPodLyrics.embeddedLyrics(at: file) {
            return DenPodLyrics.parseTimedLines(from: embedded)
        }

        return []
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
    /// Measured beside the rate, for the transcoder's automatic AAC
    /// bitrate cap (mono 160 kbps, stereo 320 kbps). Two when the file
    /// carries no readable description — the same neutral default the
    /// rate and depth fall back to above.
    let channels: UInt32
}

/// What §9.9's record takes from a Mac file's own tags and duration.
///
/// A field the file does not carry is empty or zero, never inferred: §9.9's
/// `Unknown//Unsorted` exists for exactly the file whose tags are absent, and a
/// made-up artist would put it in the wrong list.
private struct IndexFacts: Sendable {
    let title: String
    let artist: String
    let albumArtist: String
    let album: String
    let year: UInt16
    let track: UInt16
    let disc: UInt16
    let durationMilliseconds: UInt64

    /// The artist §9.9's record carries: the album artist when the file
    /// names one (a compilation's tracks credit their own performers, but
    /// the album belongs to its album artist), else the track artist.
    var displayArtist: String {
        let albumArtist = albumArtist.trimmingCharacters(in: .whitespacesAndNewlines)
        return albumArtist.isEmpty ? artist : albumArtist
    }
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
            // A symlink is staged through its target: libraries on external
            // volumes, and a staged file that itself lives on the device
            // volume, are commonly links. What must hold is that the link
            // (or the file itself) resolves to a regular, non-empty file —
            // a dangling link, a link to a directory, or a link to a
            // non-regular file is still refused, exactly as the file itself
            // would be.
            let resolved = url.standardizedFileURL.resolvingSymlinksInPath()
            let keys: Set<URLResourceKey> = [
                .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
            ]
            guard let values = try? resolved.resourceValues(forKeys: keys),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize, size > 0,
                  let hash = try? ContentHash.of(fileAt: resolved) else {
                return nil
            }

            let technical = await technicalFacts(for: url)
            return InspectedFile(hash: hash,
                                 bytes: UInt64(size),
                                 format: technical.format,
                                 sampleRate: technical.sampleRate,
                                 bitDepth: technical.bitDepth,
                                 channels: technical.channels)
        }.value
    }

    /// The codec the file at `url` actually is, from its own audio stream
    /// description (`kAudioFormatAppleLossless` vs `kAudioFormatMPEG4AAC`
    /// and friends) — or nil when the file has no readable audio track, in
    /// which case callers fall back to extension/source inference. This is
    /// what stops an ALAC `.m4a` on the device being labelled AAC-LC just
    /// because the blanket toggle is currently on.
    static func actualFormat(for url: URL) async -> AudioFormat? {
        let asset = AVURLAsset(url: url)
        guard let tracks = try? await asset.loadTracks(withMediaType: .audio),
              let track = tracks.first,
              let descriptions = try? await track.load(.formatDescriptions),
              let description = descriptions.first,
              let asbd = CMAudioFormatDescriptionGetStreamBasicDescription(
                  description)?.pointee else {
            return nil
        }
        switch asbd.mFormatID {
        case kAudioFormatAppleLossless:
            return .alac
        case kAudioFormatMPEG4AAC:
            return .aacLC
        case kAudioFormatMPEG4AAC_HE, kAudioFormatMPEG4AAC_HE_V2:
            return .heAAC
        case kAudioFormatFLAC:
            return .flac
        case kAudioFormatMPEGLayer3:
            return .mp3
        case kAudioFormatOpus:
            return .opus
        case kAudioFormatLinearPCM:
            return format(forExtension: url.pathExtension) == .aiff
                ? .aiff : .wav
        default:
            return nil
        }
    }

    private static func technicalFacts(for url: URL)
        async -> (format: AudioFormat, sampleRate: UInt32, bitDepth: UInt16,
                  channels: UInt32)
    {
        var format = format(forExtension: url.pathExtension)
        var sampleRate: UInt32 = 44_100
        var bitDepth: UInt16 = 16
        var channels: UInt32 = 2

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
            if asbd.mChannelsPerFrame > 0 {
                channels = UInt32(asbd.mChannelsPerFrame)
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

        return (format, sampleRate, bitDepth, channels)
    }

    /// §9.9's record fields as the file's own tags state them.
    ///
    /// Common metadata covers title, artist and album across the containers the
    /// device plays. Track and disc numbers, and the album artist, are
    /// container-specific tags that AVFoundation's `commonKey` vocabulary has
    /// no key for — ID3's `TRCK`/`TPOS`/`TPE2`, MP4's `trkn`/`disk`/`aART` and
    /// FLAC's `TRACKNUMBER`/`DISCNUMBER`/`ALBUMARTIST` — so they are read from
    /// the file's own bytes by `DenPodIndexWriter`, which is where the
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
            // AVFoundation's common-key vocabulary has no album-artist key
            // either (no `commonKeyAlbumArtist` exists): the tag lives in
            // the container — ID3 `TPE2`, MP4 `aART`, Vorbis `ALBUMARTIST`
            // — so it is read from the file's own bytes beside the track
            // and disc numbers, by the same parser.
            let albumArtist = DenPodIndexWriter.albumArtist(at: url)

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
                              albumArtist: albumArtist,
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
enum CoverArt {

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
                                         withExtension: "bin",
                                         subdirectory: "Firmware") {
            urls.append(bundled)
        }
        if let bundled = Bundle.main.url(forResource: "DenPodUpdate",
                                         withExtension: "bin") {
            urls.append(bundled)
        }
        if let bundled = Bundle.main.url(forResource: "update",
                                         withExtension: "bin") {
            urls.append(bundled)
        }
        // A repository checkout has no bundle: `discover()` finds the
        // workspace's `build/release/denpod-update-manifest` (after the
        // bundle's own copy), so a development run sees the same release.
        if let discovered = BundledReleaseArtifacts.discover().updateManifestURL {
            urls.append(discovered)
        }
        return urls
    }
}
