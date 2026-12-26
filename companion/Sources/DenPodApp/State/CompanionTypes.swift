// DenPod companion — shared value types for the window's state and sync preview.

import Foundation
import Observation
import SwiftUI
import DenPodCompanion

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

/// One staged track: the planner's `Track`, the Mac file its bytes come from,
/// the measured channel count the transcoder needs, and prepared lyrics.
public struct StagedTrack: Hashable, Sendable {
    public let track: Track
    public let sourceURL: URL
    public let channels: UInt32
    public var lyrics: LyricsPreparation?

    public init(track: Track,
                sourceURL: URL,
                channels: UInt32 = 2,
                lyrics: LyricsPreparation? = nil) {
        self.track = track
        self.sourceURL = sourceURL
        self.channels = channels
        self.lyrics = lyrics
    }
}

/// The monotonic stage of a sync, with a progress range that never moves
/// backwards from transfer completion into post-transfer work.
public enum SyncStage: Equatable, Sendable {
    case preparing
    case transferring(completed: Int, total: Int)
    case writingIndex
    case analysing(completed: Int, total: Int)
    case finishing

    public var progress: Double {
        switch self {
        case .preparing:
            return 0
        case let .transferring(completed, total):
            guard total > 0 else { return 0 }
            let fraction = min(1, max(0, Double(completed) / Double(total)))
            return 0.80 * fraction
        case .writingIndex:
            return 0.82
        case let .analysing(completed, total):
            guard total > 0 else { return 0.84 }
            let fraction = min(1, max(0, Double(completed) / Double(total)))
            return 0.84 + 0.14 * fraction
        case .finishing:
            return 0.98
        }
    }
}

public enum SyncRunState: Equatable, Sendable {
    case idle
    case preparing
    case running(SyncStage)
    case completed
    case cancelled
    case interrupted
    case failed

    public var isActive: Bool {
        switch self {
        case .preparing, .running: return true
        case .idle, .completed, .cancelled, .interrupted, .failed: return false
        }
    }

    public var progress: Double {
        switch self {
        case .completed: return 1
        case let .running(stage): return stage.progress
        case .preparing, .idle, .cancelled, .interrupted, .failed: return 0
        }
    }
}

/// One presentation of the connected/attached/no-device state, shared by the
/// toolbar pill, the sync footer and the menu bar.
public struct DeviceStatusPresentation: Equatable, Sendable {
    public enum Tone: Equatable, Sendable {
        case neutral
        case sync
        case warning
        case error
    }

    public let title: String
    public let subtitle: String
    public let pillText: String?
    public let help: String
    public let tone: Tone
    public let systemImage: String
    public let isServiceMode: Bool
    public let opensUpdatesAndRepair: Bool

    public init(title: String,
                subtitle: String,
                pillText: String?,
                help: String,
                tone: Tone,
                systemImage: String,
                isServiceMode: Bool,
                opensUpdatesAndRepair: Bool) {
        self.title = title
        self.subtitle = subtitle
        self.pillText = pillText
        self.help = help
        self.tone = tone
        self.systemImage = systemImage
        self.isServiceMode = isServiceMode
        self.opensUpdatesAndRepair = opensUpdatesAndRepair
    }

    public var showsConnectionPill: Bool { pillText != nil }

    public var color: Color {
        switch tone {
        case .neutral: return DenPodTheme.muted
        case .sync: return DenPodTheme.roomSync
        case .warning: return DenPodTheme.roomEmpty
        case .error: return DenPodTheme.roomError
        }
    }
}

/// A pure, human-readable preview of what a sync will do before it starts.
public struct SyncPreview: Equatable, Sendable {
    public let hasPlan: Bool
    public let copyCount: Int
    public let reduceCount: Int
    public let convertCount: Int
    public let removeCount: Int
    public let renameCount: Int
    public let knownWriteBytes: UInt64
    public let freedBytes: UInt64
    public let spareBytes: UInt64?
    public let overflowBytes: UInt64?
    public let unknownSizes: Int
    public let fitIsUnknown: Bool
    public let freeBytes: UInt64?
    public let settingsAndPlaylistsPending: Bool
    public let stagedTrackCount: Int
    public let lyricsPreparedTrackCount: Int
    public let lyricsSupplyCount: Int
    public let sonicDNAProfileCount: Int
    public let moodCompassEntryCount: Int
    public let personalLinerNoteCount: Int
    public let refusals: [PlanRefusal]
    public let lyricsWarnings: [LyricsWarningRecord]

    public init(plan: SyncPlan?,
                settingsAndPlaylistsDirty: Bool,
                stagedLyrics: [ContentHash: LyricsPreparation],
                stagedTrackCount: Int,
                personalLinerNotesCount: Int,
                sonicDNAProfileCount: Int,
                moodCompassEntryCount: Int,
                refusals: [PlanRefusal],
                lyricsWarnings: [LyricsWarningRecord]) {
        self.hasPlan = plan != nil
        self.copyCount = plan?.items.filter {
            if case .copy = $0.action { return true }
            return false
        }.count ?? 0
        self.reduceCount = plan?.items.filter {
            if case .reduce = $0.action { return true }
            return false
        }.count ?? 0
        self.convertCount = plan?.items.filter {
            switch $0.action {
            case .convert, .convertToAAC320: return true
            default: return false
            }
        }.count ?? 0
        self.removeCount = plan?.items.filter {
            if case .remove = $0.action { return true }
            return false
        }.count ?? 0
        self.renameCount = plan?.items.filter {
            if case .rename = $0.action { return true }
            return false
        }.count ?? 0
        self.knownWriteBytes = plan?.requiredBytes ?? 0
        self.freedBytes = plan?.freedBytes ?? 0
        let unknownCount: Int
        switch plan?.fit {
        case let .fits(spare)?:
            self.spareBytes = spare
            self.overflowBytes = nil
            self.fitIsUnknown = false
            unknownCount = 0
        case let .exceeds(bytes)?:
            self.spareBytes = nil
            self.overflowBytes = bytes
            self.fitIsUnknown = false
            unknownCount = plan?.unknownSizes ?? 0
        case let .unknown(_, sizes)?:
            self.spareBytes = nil
            self.overflowBytes = nil
            self.fitIsUnknown = true
            unknownCount = sizes
        case nil:
            self.spareBytes = nil
            self.overflowBytes = nil
            self.fitIsUnknown = false
            unknownCount = 0
        }
        self.unknownSizes = unknownCount
        self.freeBytes = plan?.freeBytes
        self.settingsAndPlaylistsPending = settingsAndPlaylistsDirty
        self.stagedTrackCount = stagedTrackCount
        self.lyricsPreparedTrackCount = stagedLyrics.count
        self.lyricsSupplyCount = stagedLyrics.values.filter { $0.supply != nil }.count
        self.sonicDNAProfileCount = sonicDNAProfileCount
        self.moodCompassEntryCount = moodCompassEntryCount
        self.personalLinerNoteCount = personalLinerNotesCount
        self.refusals = refusals
        self.lyricsWarnings = lyricsWarnings
    }

    public var pendingCount: Int {
        copyCount + reduceCount + convertCount + removeCount + renameCount
    }

    public var hasAnyActivity: Bool {
        pendingCount > 0 || settingsAndPlaylistsPending
            || lyricsPreparedTrackCount > 0 || personalLinerNoteCount > 0
            || sonicDNAProfileCount > 0 || moodCompassEntryCount > 0
            || !refusals.isEmpty || !lyricsWarnings.isEmpty
    }

    /// The spare-space line. A plan with unknown conversion sizes is never
    /// dressed up as a proven number.
    public var spareDescription: String {
        guard hasPlan else { return "No plan yet" }
        if fitIsUnknown {
            return "unknown until conversion is measured"
        }
        if let overflowBytes {
            return "\(Self.byteText(overflowBytes)) too much"
        }
        if let spareBytes {
            return Self.byteText(spareBytes)
        }
        return "unknown until conversion is measured"
    }

    public var writeBytesDescription: String { Self.byteText(knownWriteBytes) }
    public var freedBytesDescription: String { Self.byteText(freedBytes) }

    public static func byteText(_ bytes: UInt64) -> String {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .file
        formatter.allowedUnits = bytes >= 1_000_000_000
            ? [.useGB] : [.useMB, .useKB]
        return formatter.string(fromByteCount: Int64(clamping: bytes))
    }
}

public extension LyricsWarning {
    var summary: String {
        switch self {
        case let .linesDroppedBeyondCap(dropped):
            return "\(dropped) line\(dropped == 1 ? "" : "s") dropped past the device's 96-line cap"
        case let .linesTruncated(count):
            return "\(count) long line\(count == 1 ? "" : "s") shortened to 95 bytes"
        case let .scratchLimitReached(droppedLines):
            return "\(droppedLines) line\(droppedLines == 1 ? "" : "s") dropped at the device's 8192-byte scratch cap"
        case .noTimedLines:
            return "no timed lines to show on the device"
        case let .offsetApplied(milliseconds):
            return "offset \(milliseconds) ms baked into timestamps"
        case let .timestampsClamped(count):
            return "\(count) timestamp\(count == 1 ? "" : "s") clamped to the device's millisecond range"
        case .nonUTF8DecodedAsLatin1:
            return "non-UTF-8 lyrics decoded as ISO Latin-1"
        }
    }
}


public extension Collection where Element == LyricsWarningRecord {
    /// One calm sentence for the visible warnings strip and preview popover.
    var denPodSummary: String {
        guard !isEmpty else { return "" }
        let trackCount = Set(map(\.trackHash)).count
        var seen = Set<LyricsWarning>()
        var parts: [String] = []
        for record in self where seen.insert(record.warning).inserted {
            parts.append(record.warning.summary)
        }
        let shown = parts.prefix(3).joined(separator: "; ")
        let more = parts.count > 3 ? "; +\(parts.count - 3) more" : ""
        return "\(trackCount) track\(trackCount == 1 ? "" : "s"): \(shown)\(more)"
    }
}
