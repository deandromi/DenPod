// DenPod companion — presentation, identity and drop helpers shared by the
// library wall, the detail page and the menu bar.
//
// Keeping the small pure decisions here lets the views agree on wording and
// import kinds without duplicating the rules in every body.

import SwiftUI
import AppKit
import UniformTypeIdentifiers
import DenPodCompanion

/// Pure presentation decisions shared by the library wall, the detail page and
/// the menu bar.
enum DenPodLibraryPresentation {
    /// The library kind a sidebar section draws, or nil when the section is not
    /// a track list.
    static func sectionKind(for section: SidebarSection) -> LibraryKind? {
        switch section {
        case .albums, .artists, .tracks: return .music
        case .podcasts: return .podcasts
        case .audiobooks: return .audiobooks
        case .games: return .games
        case .playlists, .history, .discover, .settings, .updatesAndRepair: return nil
        }
    }

    /// Where a file or folder dropped on this section is staged.
    static func importKind(for section: SidebarSection) -> LibraryKind {
        switch section {
        case .podcasts: return .podcasts
        case .audiobooks: return .audiobooks
        case .games: return .games
        default: return .music
        }
    }

    static func supportsArtworkTools(for section: SidebarSection) -> Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks:
            return true
        case .playlists, .games, .history, .discover, .settings, .updatesAndRepair:
            return false
        }
    }

    static func supportsSearch(for section: SidebarSection) -> Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks, .games, .history:
            return true
        case .playlists, .discover, .settings, .updatesAndRepair:
            return false
        }
    }

    static func supportsAudioImport(for section: SidebarSection) -> Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks:
            return true
        case .playlists, .games, .settings, .updatesAndRepair, .history, .discover:
            return false
        }
    }

    static func searchPlaceholder(for section: SidebarSection) -> String {
        switch section {
        case .tracks: return "Search tracks or lyrics"
        case .history: return "Search history"
        default: return "Search \(section.title.lowercased())"
        }
    }

    static func sectionTracks(from libraryTracks: [Track],
                              for section: SidebarSection) -> [Track] {
        guard let kind = sectionKind(for: section) else { return [] }
        return libraryTracks.filter { $0.kind == kind }
    }

    static func headerSubtitle(
        for section: SidebarSection,
        displayedRowCount: Int,
        isLoadingFacts: Bool,
        podcastFeedCount: Int,
        playlistCount: Int
    ) -> String {
        if isLoadingFacts { return "Reading library…" }

        switch section {
        case .albums: return denPodCountText(displayedRowCount, singular: "album")
        case .artists: return denPodCountText(displayedRowCount, singular: "artist")
        case .tracks: return denPodCountText(displayedRowCount, singular: "track")
        case .podcasts:
            if podcastFeedCount > 0 {
                return "\(denPodCountText(podcastFeedCount, singular: "feed")) · \(denPodCountText(displayedRowCount, singular: "episode"))"
            }
            return denPodCountText(displayedRowCount, singular: "podcast")
        case .audiobooks: return denPodCountText(displayedRowCount, singular: "audiobook")
        case .playlists: return denPodCountText(playlistCount, singular: "playlist")
        case .games: return denPodCountText(displayedRowCount, singular: "game")
        case .settings, .updatesAndRepair, .history, .discover: return ""
        }
    }

    static let audioContentTypes: [UTType] = {
        var types: [UTType] = [.audio]
        let extensions = [
            "flac", "alac", "wav", "wave", "aiff", "aif",
            "mp3", "m4a", "aac", "ogg", "oga", "opus",
            "wma", "ape", "dsf", "dff"
        ]

        for ext in extensions {
            if let type = UTType(filenameExtension: ext), !types.contains(type) {
                types.append(type)
            }
        }

        return types
    }()

    /// The removal label for a row or detail selection. Device-only items are
    /// never called staged, because syncing schedules their removal from the
    /// device rather than forgetting a staged copy.
    static func removalLabel(
        for selection: LibrarySelection,
        isStaged: (Track) -> Bool
    ) -> String {
        let base: String
        switch selection {
        case .album: base = "Remove Album"
        case .artist: base = "Remove Artist"
        case .track: base = "Remove"
        }
        let tracks = selection.tracks
        guard !tracks.isEmpty else { return base }
        let stagedCount = tracks.filter(isStaged).count
        if stagedCount == tracks.count { return base + " from Staging" }
        if stagedCount == 0 { return base + " from Device" }
        return base
    }

    /// Whether any path spellings in `pendingPaths` name this track's device
    /// path under §9.4's case- and Unicode-insensitive folding.
    static func isRemovalScheduled(_ track: Track,
                                   pendingPaths: Set<String>) -> Bool {
        guard !pendingPaths.isEmpty else { return false }
        let folded = SyncPlanner.foldedDevicePath(track.path)
        return pendingPaths.contains { SyncPlanner.foldedDevicePath($0) == folded }
    }
}

/// Row identity for the library wall.
///
/// `Track.contentHash` is the identity of a track's bytes (§7.7), not of a
/// row: the same bytes can sit at two device paths, and a staged copy can
/// share a hash with a device file until the merge hides one. SwiftUI's
/// `ForEach` and the row selection state require unique ids, so a track row is
/// identified by its folded device path *and* its content hash; the row still
/// carries the exact `Track` (and therefore the exact path) for opening and
/// removal.
enum DenPodLibraryRowIdentity {
    static func trackID(for track: Track) -> String {
        "track:\(SyncPlanner.foldedDevicePath(track.path))\u{1F}\(track.contentHash.hex)"
    }

    /// Whether a store-level content-hash selection names `track`. When the
    /// view knows the selected path, it disambiguates two paths sharing one
    /// content hash; without a path the hash match is all there is.
    static func matches(track: Track, contentHashID: String?,
                        selectedPath: String?) -> Bool {
        guard let contentHashID, track.contentHash.hex == contentHashID else {
            return false
        }
        guard let selectedPath else { return true }
        return SyncPlanner.foldedDevicePath(track.path)
            == SyncPlanner.foldedDevicePath(selectedPath)
    }

    /// Whether one row is selected: an explicit row id wins; otherwise a
    /// store-level track selection matches only the track with the same path
    /// when the path is known, keeping duplicate-hash rows unambiguous.
    static func isSelected(rowID: String, rowTracks: [Track],
                           selectedRowID: String?,
                           storeSelectedTrackID: String?,
                           selectedTrackPath: String?) -> Bool {
        if let selectedRowID { return selectedRowID == rowID }
        guard let storeSelectedTrackID else { return false }
        return rowTracks.contains {
            matches(track: $0, contentHashID: storeSelectedTrackID,
                    selectedPath: selectedTrackPath)
        }
    }
}

/// Resolves the file URLs a drag-and-drop provider hands over.
///
/// Providers may supply a `URL`, an `NSURL`, a path string or the UTF-8 `file:`
/// URL data AppKit uses. Anything that is not a local file is refused rather
/// than guessed at; the store then decides whether a folder expands to audio.
enum DenPodDroppedFileURLs {
    static func fileURL(from item: Any?) -> URL? {
        if let url = item as? URL { return url.isFileURL ? url : nil }
        if let nsurl = item as? NSURL { return nsurl.isFileURL ? nsurl as URL : nil }
        if let data = item as? Data, let string = String(data: data, encoding: .utf8) {
            return fileURL(fromString: string)
        }
        if let string = item as? String { return fileURL(fromString: string) }
        return nil
    }

    static func fileURL(fromString raw: String) -> URL? {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        if let url = URL(string: trimmed), url.isFileURL {
            return url
        }
        if trimmed.hasPrefix("/") {
            return URL(fileURLWithPath: trimmed)
        }
        return nil
    }

    @MainActor
    static func loadURL(from provider: NSItemProvider) async -> URL? {
        await withCheckedContinuation { continuation in
            provider.loadItem(forTypeIdentifier: UTType.fileURL.identifier,
                              options: nil) { item, _ in
                continuation.resume(returning: fileURL(from: item))
            }
        }
    }
}

@MainActor
enum DenPodDropHandler {
    /// Accept a set of dragged providers and hand the resolved local URLs to
    /// `store.addURLs`, which expands folders and stages through the app.
    static func importDropped(
        providers: [NSItemProvider],
        kind: LibraryKind,
        into store: CompanionStore,
        onError: @escaping @MainActor (String) -> Void
    ) -> Bool {
        let matching = providers.filter {
            $0.hasItemConformingToTypeIdentifier(UTType.fileURL.identifier)
        }
        guard !matching.isEmpty else { return false }
        Task { @MainActor in
            var urls: [URL] = []
            for provider in matching {
                if let url = await DenPodDroppedFileURLs.loadURL(from: provider),
                   FileManager.default.fileExists(atPath: url.path) {
                    urls.append(url)
                }
            }
            guard !urls.isEmpty else {
                onError("Dropped items were not readable files or folders.")
                return
            }
            await store.addURLs(urls, kind: kind)
        }
        return true
    }
}

@MainActor
enum DenPodLibraryImportActions {
    static func importPath(_ path: String, kind: LibraryKind,
                           into store: CompanionStore,
                           onStart: @escaping @MainActor () -> Void) {
        let url = DenPodDroppedFileURLs.fileURL(fromString: path)
            ?? URL(fileURLWithPath: path)
        Task { @MainActor in
            onStart()
            await store.addURLs([url], kind: kind)
        }
    }

    static func presentAddFolderPanel(kind: LibraryKind,
                                      into store: CompanionStore,
                                      onStart: @escaping @MainActor () -> Void) {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = true
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.prompt = "Add Folder"
        panel.message = "Choose folders to add audio files from."
        guard panel.runModal() == .OK else { return }
        let urls = panel.urls
        guard !urls.isEmpty else { return }
        Task { @MainActor in
            onStart()
            await store.addURLs(urls, kind: kind)
        }
    }
}

// MARK: - Small shared formatting

/// 44100 becomes "44.1 kHz"; 48000 becomes "48 kHz". Never a rounded lie.
func denPodSampleRateText(_ hertz: UInt32) -> String {
    let khz = Double(hertz) / 1000
    if khz.rounded() == khz { return "\(Int(khz)) kHz" }
    return String(format: "%.1f kHz", khz)
}

/// The one format line, so a row and its detail cannot disagree.
func denPodFormatLine(for track: Track, bitrateKbps: Int?) -> String {
    var parts = [
        track.format.name,
        denPodSampleRateText(track.sampleRate),
        "\(track.bitDepth)-bit"
    ]
    if let bitrateKbps {
        parts.append("\(bitrateKbps) kbps")
    }
    return parts.joined(separator: " · ")
}

/// The file's name without its extension, used only when the file has no title.
func denPodDisplayFilename(_ track: Track) -> String {
    let name = URL(fileURLWithPath: track.path).deletingPathExtension().lastPathComponent
    return name.isEmpty ? track.path : name
}

func denPodCountText(_ count: Int, singular: String) -> String {
    "\(count) \(singular)\(count == 1 ? "" : "s")"
}

/// The format summary for a group of tracks, or nil when the setting is off.
///
/// A mixed group says so rather than showing the first track's numbers as if
/// they were the album's. §14.2: a number carries its source, and "the album is
/// 44.1 kHz" is not true when half of it is 96.
func denPodAlbumFormatLine(
    for tracks: [Track],
    facts: [ContentHash: TrackFacts],
    showFormat: Bool
) -> String? {
    guard showFormat, let first = tracks.first else { return nil }

    let formats = Set(tracks.map(\.format.name))
    if formats.count > 1 {
        return "Mixed formats · \(denPodCountText(tracks.count, singular: "track"))"
    }

    let rates = Set(tracks.map(\.sampleRate))
    let depths = Set(tracks.map(\.bitDepth))

    var parts: [String] = [first.format.name]
    parts.append(rates.count == 1
        ? denPodSampleRateText(first.sampleRate)
        : "mixed rates")
    parts.append(depths.count == 1
        ? "\(first.bitDepth)-bit"
        : "mixed depths")

    let bitrates = Set(tracks.compactMap { facts[$0.contentHash]?.bitrateKbps })
    if bitrates.count == 1, let bitrate = bitrates.first {
        parts.append("\(bitrate) kbps")
    }

    return parts.joined(separator: " · ")
}
