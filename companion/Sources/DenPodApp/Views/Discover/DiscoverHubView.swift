// DenPod companion — Discover hub.
//
// The museum's east wing: journeys through Sonic DNA, the mood compass,
// memory pins, read-only library archaeology, audio craft and the studio/archive
// tools. Everything here is local and user-initiated; the hub only switches
// between the six quiet rooms below it.

import AVFoundation
import CoreMedia
import Foundation
import SwiftUI
import DenPodCompanion

// MARK: - Shared Discover helpers

/// The display facts a Discover view needs beyond `Track`'s sync fields.
///
/// Read from the file's own metadata when it is reachable; an unreachable file
/// keeps an empty title/artist/album and falls back to its filename, never to a
/// guessed tag.
struct DiscoverTrackInfo: Hashable, Sendable {
    let track: Track
    let title: String
    let artist: String
    let album: String
    let durationMS: UInt32
    /// Album artist from the file's own tag, when present (BA2). Used by
    /// archaeology album grouping so compilations stay together.
    let albumArtist: String
    /// One-based track number from the file's tag, when present.
    let trackNumber: Int?
    /// Declared track total from a "3/12"-style tag, when present.
    let trackTotal: Int?
    /// One-based disc number from the file's tag, when present.
    let discNumber: Int?
    /// Declared disc total from a "1/2"-style tag, when present.
    let discTotal: Int?
    /// SHA-256 of the embedded cover art, when the file carries one.
    let coverHash: ContentHash?

    init(track: Track, title: String, artist: String, album: String,
         durationMS: UInt32, albumArtist: String = "",
         trackNumber: Int? = nil, trackTotal: Int? = nil,
         discNumber: Int? = nil, discTotal: Int? = nil,
         coverHash: ContentHash? = nil) {
        self.track = track
        self.title = title
        self.artist = artist
        self.album = album
        self.durationMS = durationMS
        self.albumArtist = albumArtist
        self.trackNumber = trackNumber
        self.trackTotal = trackTotal
        self.discNumber = discNumber
        self.discTotal = discTotal
        self.coverHash = coverHash
    }

    var displayTitle: String {
        let trimmed = title.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmed.isEmpty { return trimmed }
        let name = URL(fileURLWithPath: track.path)
            .deletingPathExtension().lastPathComponent
        return name.isEmpty ? track.path : name
    }

    var displayArtist: String {
        let trimmed = artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? "Unknown artist" : trimmed
    }

    var albumValue: String? {
        let trimmed = album.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    var durationSeconds: Int { Int(durationMS / 1000) }

    var durationLabel: String {
        DiscoverFormat.clock(milliseconds: UInt64(durationMS))
    }

    var subtitle: String {
        if let albumValue { return "\(displayArtist) — \(albumValue)" }
        return displayArtist
    }
}

/// Small formatting helpers shared by the Discover views.
enum DiscoverFormat {
    /// Milliseconds as `m:ss`, or `h:mm:ss` past the hour.
    static func clock(milliseconds: UInt64) -> String {
        let totalSeconds = milliseconds / 1000
        let hours = totalSeconds / 3600
        let minutes = (totalSeconds % 3600) / 60
        let seconds = totalSeconds % 60
        if hours > 0 {
            return String(format: "%d:%02d:%02d", hours, minutes, seconds)
        }
        return String(format: "%d:%02d", minutes, seconds)
    }

    static func clock(seconds: Int) -> String {
        clock(milliseconds: UInt64(max(0, seconds)) * 1000)
    }

    static func shortDate(unixSeconds: UInt64) -> String {
        Date(timeIntervalSince1970: TimeInterval(unixSeconds))
            .formatted(date: .abbreviated, time: .shortened)
    }

    static func countText(_ count: Int, singular: String) -> String {
        "\(count) \(singular)\(count == 1 ? "" : "s")"
    }

    /// Parse a person's `m:ss`, `h:mm:ss` or plain-seconds position into
    /// milliseconds. Returns nil rather than guessing on malformed input.
    static func parsePositionMilliseconds(_ raw: String) -> UInt32? {
        let text = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !text.isEmpty else { return nil }
        let parts = text.split(separator: ":", omittingEmptySubsequences: false)
            .map(String.init)
        guard parts.count <= 3 else { return nil }
        var total: UInt64 = 0
        for part in parts {
            guard !part.isEmpty,
                  part.allSatisfy({ $0.isNumber }),
                  let value = UInt64(part) else { return nil }
            let (multiplied, overflowM) = total.multipliedReportingOverflow(by: 60)
            let (added, overflowA) = multiplied.addingReportingOverflow(value)
            guard !overflowM, !overflowA else { return nil }
            total = added
        }
        guard total <= UInt64(UInt32.max / 1000) else { return nil }
        return UInt32(total * 1000)
    }

    /// A filename or playlist name that cannot escape its directory or be
    /// refused by `PlaylistCodec.sanitizeName`.
    static func safeName(_ raw: String, fallback: String) -> String {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        var cleaned = ""
        for character in trimmed {
            switch character {
            case "/", "\\", ":", "\0":
                cleaned.append("-")
            default:
                cleaned.append(character)
            }
        }
        let result = cleaned.trimmingCharacters(
            in: CharacterSet(charactersIn: ". "))
        return result.isEmpty ? fallback : result
    }
}

/// Reads and caches local facts for Discover views. Nothing here modifies a
/// file or contacts the network.
@MainActor
enum DiscoverLibrary {
    /// Load tags and durations for `tracks`, in bounded batches so a large
    /// library never opens more than a few files at once.
    static func loadInfos(for tracks: [Track],
                          deviceRoot: URL? = nil) async -> [ContentHash: DiscoverTrackInfo] {
        guard !tracks.isEmpty else { return [:] }
        let facts = await LibraryMedia.allFacts(for: tracks, deviceRoot: deviceRoot)
        var result: [ContentHash: DiscoverTrackInfo] = [:]
        result.reserveCapacity(tracks.count)

        let chunkSize = 8
        var start = 0
        while start < tracks.count {
            if Task.isCancelled { break }
            let end = min(start + chunkSize, tracks.count)
            let chunk = Array(tracks[start..<end])

            let loaded = await withTaskGroup(
                of: (ContentHash, UInt32, DenPodIndexWriter.DenPodTagNumbers, String, ContentHash?).self
            ) { group in
                for track in chunk {
                    let hash = track.contentHash
                    let url = LibraryMedia.fileURL(for: track, deviceRoot: deviceRoot)
                    group.addTask {
                        guard let url else {
                            return (hash, 0, .none, "", nil)
                        }
                        let ms = await durationMilliseconds(for: url)
                        let numbers = DenPodIndexWriter.numbers(at: url)
                        let albumArtist = DenPodIndexWriter.albumArtist(at: url)
                        let coverHash = await AudioInspection.coverHash(for: url)
                        return (hash, ms, numbers, albumArtist, coverHash)
                    }
                }
                var map: [ContentHash: (UInt32, DenPodIndexWriter.DenPodTagNumbers, String, ContentHash?)] = [:]
                for await (hash, ms, numbers, albumArtist, coverHash) in group {
                    map[hash] = (ms, numbers, albumArtist, coverHash)
                }
                return map
            }

            for track in chunk {
                let metadata = facts[track.contentHash]?.metadata
                let extra = loaded[track.contentHash]
                let numbers = extra?.1 ?? .none
                result[track.contentHash] = DiscoverTrackInfo(
                    track: track,
                    title: metadata?.title ?? "",
                    artist: metadata?.artist ?? "",
                    album: metadata?.album ?? "",
                    durationMS: extra?.0 ?? 0,
                    albumArtist: extra?.2 ?? "",
                    trackNumber: numbers.track > 0 ? Int(numbers.track) : nil,
                    trackTotal: numbers.trackTotal > 0 ? Int(numbers.trackTotal) : nil,
                    discNumber: numbers.disc > 0 ? Int(numbers.disc) : nil,
                    discTotal: numbers.discTotal > 0 ? Int(numbers.discTotal) : nil,
                    coverHash: extra?.3 ?? nil
                )
            }
            start = end
        }
        return result
    }

    /// Infos in the library's own order, with an empty fallback for a track
    /// whose facts have not finished loading yet.
    static func orderedTracks(_ tracks: [Track],
                              infos: [ContentHash: DiscoverTrackInfo]) -> [DiscoverTrackInfo] {
        tracks.map { track in
            infos[track.contentHash] ?? DiscoverTrackInfo(
                track: track, title: "", artist: "", album: "", durationMS: 0)
        }
    }

    /// Read the already-cached Sonic DNA profiles for `tracks`. This never
    /// analyses; callers use `store.analyseSonicDNA(for:)` only on an explicit
    /// person's action.
    static func cachedProfiles(for tracks: [Track],
                               store: CompanionStore) async -> [ContentHash: SonicDNA] {
        var profiles: [ContentHash: SonicDNA] = [:]
        for track in tracks {
            if Task.isCancelled { break }
            if let dna = await store.sonicDNA(for: track) {
                profiles[track.contentHash] = dna
            }
        }
        return profiles
    }

    private nonisolated static func durationMilliseconds(for url: URL) async -> UInt32 {
        let asset = AVURLAsset(url: url)
        guard let duration = try? await asset.load(.duration) else { return 0 }
        let seconds = CMTimeGetSeconds(duration)
        guard seconds.isFinite, seconds > 0 else { return 0 }
        let milliseconds = (seconds * 1000).rounded()
        guard milliseconds <= Double(UInt32.max) else { return UInt32.max }
        return UInt32(max(0, milliseconds))
    }
}

/// Readiness gate for Studio actions that consume loaded library metadata
/// (DJ2). Parents pass `isLoadingLibrary` down; actions stay disabled with a
/// calm note until tags and durations have finished loading.
struct DiscoverLibraryReadiness: Equatable, Sendable {
    let isLoading: Bool
    let trackCount: Int

    var isReady: Bool { !isLoading && trackCount > 0 }

    /// Calm feedback shown while metadata is still on its way.
    var pendingNote: String? {
        isLoading ? "Reading your library’s tags and durations…" : nil
    }

    /// Plain-language reason an action is unavailable right now.
    var blockedNote: String? {
        if isLoading {
            return "Reading your library — this action unlocks when the tags and durations finish loading."
        }
        if trackCount == 0 {
            return "Add music to your library first."
        }
        return nil
    }
}

extension View {
    /// The quiet input field used inside Discover forms: `surface` ground,
    /// one hairline, sans-serif text — never a heavy card.
    func discoverInputField() -> some View {
        self
            .textFieldStyle(.plain)
            .font(DenPodTheme.infoFont)
            .foregroundStyle(DenPodTheme.ink)
            .padding(.horizontal, 9)
            .padding(.vertical, 6)
            .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 7))
            .overlay {
                RoundedRectangle(cornerRadius: 7)
                    .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
            }
    }
}

// MARK: - The hub

public enum DiscoverSection: String, CaseIterable, Identifiable, Sendable {
    case journey
    case moodCompass
    case memoryPins
    case archaeology
    case audioCraft
    case studioArchive

    public var id: String { rawValue }

    public var title: String {
        switch self {
        case .journey: return "Journey"
        case .moodCompass: return "Mood Compass"
        case .memoryPins: return "Memory Pins"
        case .archaeology: return "Archaeology"
        case .audioCraft: return "Audio Craft"
        case .studioArchive: return "Studio & Archive"
        }
    }
}

public struct DiscoverHubView: View {
    @Environment(CompanionStore.self) private var store
    @State private var section: DiscoverSection = .journey
    /// L9: set once the person dismisses the On-the-Go strip so it does not
    /// stay pinned forever.
    @State private var onTheGoDismissed = false
    /// L9: inline confirmation shown after a successful import.
    @State private var onTheGoConfirmation: String?

    public init() {}

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header
            sectionPicker
            onTheGoStrip
            BatchSonicDNABar()

            Group {
                switch section {
                case .journey:
                    MusicalJourneyView()
                case .moodCompass:
                    MoodCompassView()
                case .memoryPins:
                    MemoryPinsView()
                case .archaeology:
                    LibraryArchaeologyView()
                case .audioCraft:
                    AudioCraftView()
                case .studioArchive:
                    CollectionsStudioView()
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .denPodArrival(on: section)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Discover")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Musical journeys, mood, memories, mastering & transitions and the studio archive — computed on this Mac.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.horizontal, 28)
        .padding(.top, 28)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var sectionPicker: some View {
        Picker("Discover section", selection: $section) {
            ForEach(DiscoverSection.allCases) { item in
                Text(item.title).tag(item)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .accessibilityLabel("Discover section")
        .frame(maxWidth: 760, alignment: .leading)
        .padding(.horizontal, 28)
        .padding(.top, 12)
        .padding(.bottom, 10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.canvas)
        .denPodBlockHairline()
    }

    /// The calm editorial strip shown when the device's On-the-Go playlist
    /// (state-log type 10, key 1) was imported: one click turns it into a
    /// local playlist or a mixtape document. Nothing is written back to the
    /// iPod — the strip says so in plain words.
    @ViewBuilder
    private var onTheGoStrip: some View {
        if !store.onTheGoHashes.isEmpty && !onTheGoDismissed {
            VStack(alignment: .leading, spacing: 10) {
                HStack(alignment: .firstTextBaseline) {
                    Text("On-the-Go from iPod")
                        .font(DenPodTheme.headingFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Spacer(minLength: 12)

                    Button("Dismiss") {
                        onTheGoDismissed = true
                        onTheGoConfirmation = nil
                    }
                    .buttonStyle(.glass)
                    .controlSize(.small)
                    .font(DenPodTheme.metaFont)
                }

                Text(onTheGoDetail)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                HStack(spacing: 12) {
                    Button("Import as Playlist") {
                        store.importOnTheGoAsPlaylist(name: "On-the-Go from iPod")
                        onTheGoConfirmation = store.statusMessage
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)

                    Button("Import as Mixtape") {
                        store.importOnTheGoAsMixtape(title: "On-the-Go from iPod")
                        onTheGoConfirmation = store.statusMessage
                    }
                    .buttonStyle(.glass)
                }

                if let onTheGoConfirmation {
                    Text(onTheGoConfirmation)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.roomSync)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 14)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(DenPodTheme.canvas)
            .denPodBlockHairline()
        }
    }

    private var onTheGoDetail: String {
        let count = store.onTheGoHashes.count
        return "\(count) track\(count == 1 ? "" : "s") saved on the device. Import them here — nothing is written back to the iPod."
    }
}
