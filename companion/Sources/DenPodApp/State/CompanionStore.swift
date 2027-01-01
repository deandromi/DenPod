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

/// The window's state: settings, the staged library, the device and the sync.
@Observable
@MainActor
public final class CompanionStore {

    // MARK: - collaborators

    public let monitor: DeviceMonitor

    @ObservationIgnored let preferencesStore: CompanionPreferencesStore
    @ObservationIgnored let podcastStore: PodcastStore
    @ObservationIgnored let lyricsLookupTransport: (any HTTPTransport)?
    @ObservationIgnored let artworkTransport: (any HTTPTransport)?
    @ObservationIgnored let deviceEjector: DeviceEjector

    /// The stale-temporary sweep `startSync()` awaits before taking its
    /// plan, or nil for the production detached `SyncExecutor` sweep.
    /// Injectable so a test can park a sync inside the sweep — the window
    /// where the single-flight guard and the device recheck must hold —
    /// and release it deterministically, instead of racing directory
    /// mutations amid an active deletion.
    @ObservationIgnored let staleTemporarySweeper: (@Sendable (URL) async -> Void)?

    @ObservationIgnored nonisolated let testRootToCleanUp: URL?
    @ObservationIgnored nonisolated let testPreferencesSuiteToCleanUp: String?
    @ObservationIgnored var preferencesLoaded = false
    @ObservationIgnored var podcastFeedsLoaded = false
    @ObservationIgnored var lastPodcastPersistFailure: String?
    @ObservationIgnored let syncCancellationLock = OSAllocatedUnfairLock(initialState: false)
    @ObservationIgnored var prefetchTask: Task<Void, Never>?
    @ObservationIgnored var artworkFetchTask: Task<ArtworkBatchResult, Never>?
    @ObservationIgnored let artworkCancellationLock = OSAllocatedUnfairLock(initialState: false)

    public var isShowingFirstInstall: Bool = false
    public var isShowingRepair: Bool = false

    /// One rule for the sidebar, application menu and menu bar extra.
    var activeImports = 0
    public internal(set) var hasCompletedFirstInstall: Bool

    // MARK: - navigation and appearance

    /// Shared Find Everywhere search/filter state (⌘F).
    public let searchState: LibrarySearchState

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
        public static let playbackSpeed = SettingsFields(rawValue: 1 << 16)
    }

    public var convertAllToAAC320: Bool = false {
        didSet {
            if oldValue != convertAllToAAC320 {
                // CC13: the staged path is a staging-time fact, but the
                // planner picks the container from the switch as it stands at
                // plan time. Re-derive the staged paths so a track staged as
                // `.m4a` under the switch is never planned, after the switch
                // turns off, as a plain copy of its original bytes under that
                // `.m4a` name.
                rederiveStagedDestinationPaths()
                recomputePlan()
            }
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
    public var volumeLimitLevel: DeviceSettings.VolumeLimitLevel = .off {
        didSet { noteSettingsFieldEdited(.volumeLimit) }
    }
    /// Legacy boolean bridge over `volumeLimitLevel` (`true` maps to `.percent80`).
    public var volumeLimitEnabled: Bool {
        get { volumeLimitLevel != .off }
        set { volumeLimitLevel = newValue ? .percent80 : .off }
    }
    /// The playback rate written to `settings.bin` byte 36 — the firmware's
    /// five levels, `DeviceSettings.DevicePlaybackSpeed`. Like every settings
    /// field here, an edit marks the field dirty so a device read in flight
    /// cannot overwrite it.
    public var playbackSpeed: DeviceSettings.DevicePlaybackSpeed = .normal {
        didSet { noteSettingsFieldEdited(.playbackSpeed) }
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

    /// Fields edited since the last clean hydration/write. Captured by
    /// `reloadDevice()` before its first `await` and consulted again after,
    /// so neither a pre-read edit nor one made during "Reading device…"
    /// is overwritten by the device's values.
    @ObservationIgnored var dirtySettingsFields: SettingsFields = []

    /// Playlists edited since the last clean hydration/write, tracked
    /// apart from the settings fields because hydration merges local
    /// playlists under the device's instead of replacing them.
    @ObservationIgnored var playlistsDirty = false

    /// The device whose playlist list `playlistsDirty` belongs to. Nil while
    /// the dirty edits were made with no device connected. Dirty playlist
    /// edits are authority only for the device they were made on: switching
    /// devices or disconnecting clears them so the next device's playlists
    /// hydrate cleanly instead of a stale list replacing its `.m3u` files.
    @ObservationIgnored var playlistDirtyDeviceID: String?

    /// True while `applyDeviceSettings`/`hydrateDeviceSettings` assigns
    /// fields: those assignments are the device's values arriving, not
    /// edits, and must not mark themselves dirty.
    @ObservationIgnored var isApplyingDeviceSettings = false

    /// Bumped on every settings edit (field edit or `markSettingsChanged()`).
    /// `reloadDevice()` captures it before awaiting and compares after, so
    /// an edit landing mid-read is known even when it named no field.
    @ObservationIgnored var settingsEditGeneration: UInt64 = 0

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
    @ObservationIgnored var podcastFeedsGeneration: UInt64 = 0
    public internal(set) var isRefreshingPodcasts: Bool = false
    public var scrobbleProvider: ScrobbleProviderKind = .listenBrainz {
        didSet { persistPreferences() }
    }
    public var listenBrainzToken: String = ""
    public var lastFMAPIKey: String = ""
    public var lastFMSessionKey: String = ""
    public var lastFMAPISecret: String = ""
    public internal(set) var pendingScrobbleCount: Int = 0
    public internal(set) var lastScrobbledSequence: UInt32 = 0
    public internal(set) var importedScrobbles: [ScrobbleEntry] = []
    /// True while a scrobble flush is on the wire. A second flush asked for
    /// mid-flight would read the same outbox and send the same plays again,
    /// so it is refused rather than queued.
    public internal(set) var isFlushingScrobbles: Bool = false
    /// True while a 0xDF state-log import is in flight. A second import asked
    /// for mid-flight would interleave its awaits with the first one's
    /// snapshot, index-cache, pin and watermark mutations, so it is refused
    /// rather than queued (PI4) — the same single-flight rule
    /// `isFlushingScrobbles` gives the flush. The two guards cross-refuse, so
    /// an import and a flush never run their store read-modify-writes
    /// concurrently (CC12).
    public internal(set) var isImportingStateLog: Bool = false
    /// Identities the service accepted this session whose local cleanup is
    /// unconfirmed, for the case no volume is mounted to hold
    /// `ScrobbleHistoryStore`'s tombstone file. Session memory only: a
    /// relaunch with no volume is the documented at-least-once window, not
    /// an exactly-once claim.
    @ObservationIgnored var sessionSentIdentities: Set<String> = []
    /// The aggregated listening history the History section shows (§2.7):
    /// ring plays, imported plays and last positions, merged without
    /// double-counting by `ListeningHistory.build`. Rebuilt whenever the
    /// sources change (state-log import, device refresh, scrobble flush);
    /// it is a view of imported data, never a second library (§7.3).
    public internal(set) var listeningHistory: ListeningHistorySummary = .empty
    public internal(set) var lastStateLogFailure: StateLogFailure?
    /// The On-the-Go playlist the device last saved (state-log type 10, key
    /// 1), as content-hash low words in play order. Derived from the retained
    /// state-log snapshot, so it appears after a 0xDF import and never claims
    /// a list the device did not write. The import also updates observed
    /// state (`statusMessage`, `listeningHistory`), which is what re-renders
    /// the views that read this.
    public var onTheGoHashes: [UInt64] {
        lastStateLogSnapshot?.onTheGoHashes ?? []
    }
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

    @ObservationIgnored var fetchedCoverOrder: [ContentHash] = []
    @ObservationIgnored var isEvictingCovers = false

    public internal(set) var downloadingEpisodeIDs: Set<String> = []
    public internal(set) var serviceModeStatus: ServiceModeStatus?
    /// Why the last explicit Service Mode query failed, when it did. The
    /// status is then unknown (`serviceModeStatus == nil`) rather than a
    /// fabricated "read-only, can unlock".
    public internal(set) var serviceModeStatusError: String?
    public internal(set) var serviceModeAwaitingConfirm: Bool = false
    public internal(set) var settingsAndPlaylistsDirty: Bool = false
    public let editorialCache: EditorialCacheStore
    /// The permanent store device memory pins are imported into and the
    /// Discover views read. Injected by tests; under XCTest the default points
    /// inside the per-test temporary root instead of Application Support.
    public let memoryPinStore: MemoryPinStore
    /// The permanent store for personal liner notes. Injected by tests so a
    /// suite never reads or writes the person's real notes.
    public let personalLinerNotesStore: PersonalLinerNotesStore
    public internal(set) var activeManifest: UpdateManifest?

    // MARK: - batch artwork, lyrics and podcast lookup state

    public internal(set) var isFetchingArtwork: Bool = false
    public internal(set) var artworkBatchProgress: ArtworkBatchProgress?
    public var artworkStatusMessage: String?
    public internal(set) var isFetchingLyrics: Bool = false
    public internal(set) var storageBreakdown: StorageBreakdown?
    /// The release manifest bundled with this app build, loaded from
    /// `BundledReleaseArtifacts.discover()`'s manifest. Kept separately from
    /// `activeManifest` (which an online feed may replace) so bundled-artifact
    /// verification always has the manifest matching the bundle.
    public internal(set) var bundledManifest: UpdateManifest?

    // MARK: - watch folder and batch Sonic DNA state

    /// The persisted watch-folder configuration, loaded by
    /// `loadWatchFolderState()` when a panel asks for it. Nil until loaded or
    /// when no folder has ever been chosen.
    public internal(set) var watchFolderConfig: WatchFolderConfig?
    /// New or changed audio files the last watch-folder scan found and the
    /// person has not imported yet. Replaced, never appended, on each scan:
    /// the diff is always computed against the last committed snapshot, so
    /// un-imported files stay listed until the person imports them.
    public internal(set) var watchInboxURLs: [URL] = []
    /// The exact snapshot that produced `watchInboxURLs`. Captured alongside
    /// the URLs so `importWatchFolderInbox()` commits the snapshot that
    /// produced them — never a newer one that includes files still arriving.
    public internal(set) var watchInboxSnapshot: WatchFolderSnapshot?
    /// Relative paths the last scan found missing from the watched folder.
    /// Surfaced so the person can prune staged tracks whose files are gone.
    public internal(set) var watchRemovedPaths: [String] = []
    /// Non-audio entries the last scan skipped, so the person knows why
    /// some files did not appear in the inbox.
    public internal(set) var watchIgnoredCount: Int = 0
    public internal(set) var watchFolderStatus: String?
    public internal(set) var isScanningWatchFolder = false
    public internal(set) var isWatchingFolderAutomatically = false
    /// Single-flight guard for `importWatchFolderInbox()`. Set synchronously
    /// before the first await so a second import press is refused rather
    /// than interleaving its snapshot commit with the first.
    public internal(set) var isImportingWatchInbox: Bool = false

    /// The live batch Sonic DNA progress, nil until a batch has started.
    public internal(set) var batchAnalysisProgress: BatchAnalysisProgress?
    /// The CPU budget the next batch starts with and a running batch is
    /// retuned to through `setBatchBudget(_:)`.
    public internal(set) var batchAnalysisBudget: BatchAnalysisBudget = .balanced
    public internal(set) var batchAnalysisStatus: String?
    /// True while `startBatchSonicDNA` is hashing library files to build the
    /// work list, before the analyzer itself starts. The Cancel button stays
    /// live during this phase.
    public internal(set) var isPreparingBatchSonicDNA: Bool = false
    /// Bumped whenever the local Sonic DNA cache gains a profile or a batch
    /// run finishes, so open Discover views (Mood Compass, Journey, Find
    /// Similar) refresh immediately instead of waiting for a manual reload.
    public internal(set) var sonicDNAGeneration: Int = 0
    /// Bumped by the Tag Editor and Archaeology when library metadata
    /// changes, so open views refresh live.
    public internal(set) var tagEditGeneration: Int = 0

    @ObservationIgnored var watchFolderMonitor: LibraryWatchFolderMonitor?
    @ObservationIgnored var watchFolderMonitorPath: String?
    @ObservationIgnored var batchAnalyzer: BatchSonicDNAAnalyzer?
    @ObservationIgnored var batchRunInFlight = false
    @ObservationIgnored var batchPreparingTask: Task<[BatchAnalysisItem], Never>?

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

    /// One canonical record per staged content hash: the track model, its Mac
    /// source URL, measured channel count and prepared lyrics in one place
    /// instead of five parallel containers. `stagedOrder` preserves insertion
    /// order for the `stagedTracks` compatibility view.
    var stagedRecords: [ContentHash: StagedTrack] = [:]
    var stagedOrder: [ContentHash] = []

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
    @ObservationIgnored var pendingDeviceRemovalIdentities: [String: ContentHash] = [:]
    @ObservationIgnored var pendingDeviceRemovalDeviceID: String?

    /// What the mounted device holds, as of the last read.
    public internal(set) var deviceSnapshot: DeviceSnapshot = DeviceSnapshot(
        entries: [], freeBytes: 0)

    /// The device whose snapshot and playlists were last read cleanly.
    /// Nil while the first read for the connected device is still running
    /// (or after a disconnect / device change): until it is set, the
    /// snapshot is the empty placeholder the store starts with, and a
    /// settings-only sync must not write an index or playlists from it.
    public internal(set) var snapshotLoadedDeviceID: String?

    /// True while a `reloadDevice()` read is in flight, so a sync asked to
    /// wait for the snapshot joins that read instead of starting a second.
    public internal(set) var isReloading = false

    /// The in-flight reload (see `reloadDevice()`), and whether another
    /// caller arrived while it ran — so it runs once more after this one
    /// instead of the caller spin-waiting for the flag above.
    @ObservationIgnored var reloadInFlightTask: Task<Void, Never>?
    @ObservationIgnored var reloadPendingAfterCurrent = false
    @ObservationIgnored var lastReloadResult = false

    /// The whole sync as computed before anything is written (§7.7).
    public internal(set) var currentPlan: SyncPlan?

    public internal(set) var isSyncing: Bool = false

    /// High-level run state; `syncStage` exposes the active stage.
    public internal(set) var syncRunState: SyncRunState = .idle

    /// True from `startSync()`'s first synchronous step until it returns.
    /// `isSyncing` alone cannot guard a second start: it is only set once
    /// the reload and temporary sweep have finished, so a second press
    /// during those awaits passed the guard and ran a concurrent sync on
    /// the same volume (whose sweep could delete the first sync's live
    /// temporaries). Set synchronously before any await and held for the
    /// whole call, including preparation of a settings-only sync.
    public internal(set) var isSyncStarting: Bool = false

    public internal(set) var isCancellingSync: Bool = false

    /// 0…1 over the plan's items, including the one retry §7.7 allows.
    public internal(set) var syncProgress: Double = 0.0

    /// The files whose two attempts both failed, in the order the queue gave up.
    public internal(set) var lastFailures: [SyncQueue.Failure] = []

    /// What normalising the staged tracks' lyrics had to give up — lines
    /// dropped past the device's caps, long lines shortened, a source with
    /// no timed line to show — each tied to its track and `.lrc` path. The
    /// lyrics that reach the device are already inside its caps; this list
    /// is how the person is told what changed on the way, so a missing verse
    /// is never a silent truncation (§7.7).
    public internal(set) var lyricsWarnings: [LyricsWarningRecord] = []

    /// True after a cable was pulled (or a sync stopped) while work was pending.
    public internal(set) var interruptedResumeAvailable: Bool = false

    public internal(set) var availableUpdate: UpdateDecision?
    public internal(set) var statusMessage: String?

    /// The last index-write failure, surfaced beside status in the window.
    public internal(set) var indexWriteError: String?

    /// Where the startup check's release description comes from.
    ///
    /// nil in the app: `checkForUpdates()` then reads `updateFeedURL` (§3.10's
    /// feed) and falls back to the manifest installed beside the app. The suite
    /// sets it so §7.8's flows are decided from a release it wrote, rather than
    /// from whatever this machine happens to have installed.
    @ObservationIgnored
    public var releaseManifestProvider: (@Sendable () async -> UpdateManifest?)? = nil

    // MARK: - private state

    @ObservationIgnored var interruptedWhileSyncing = false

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
    @ObservationIgnored var deviceFileHashByPath: [String: ContentHash] = [:]

    @ObservationIgnored let serviceModeTransport: any ServiceModeTransport
    @ObservationIgnored let secretStore: any SecretStore
    @ObservationIgnored let firstInstallStore: any FirstInstallPreferenceStoring
    @ObservationIgnored var settingsUpdatedUnixSeconds: UInt64 = 0

    /// The last state-log snapshot imported this session, and the index
    /// records its hashes were joined against. Retained so the history
    /// summary can be rebuilt after a flush or a device refresh without
    /// re-reading the state image; session memory only, like the staged
    /// library (§7.3).
    @ObservationIgnored var lastStateLogSnapshot: StateLogSnapshot?
    @ObservationIgnored var lastHistoryIndexTracks: [DenPodIndexTrack] = []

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
                personalLinerNotesStore: PersonalLinerNotesStore? = nil,
                searchState: LibrarySearchState? = nil) {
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
        self.searchState = searchState ?? LibrarySearchState()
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
}
