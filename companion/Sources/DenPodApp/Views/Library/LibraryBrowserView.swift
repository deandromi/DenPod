// DenPod companion — the museum's library wall.
//
// §5 is the rule this file follows: a quiet ground, a strict grid, and one
// object at a time. The ground is pure #FFFFFF, the only line is the 1 px
// hairline under a block, and selection is a mark — a 3 pt accent bar and an
// accent title — never a filled row. No cards, rounded corners, shadows or
// gradients touch the content.
//
// §7.5's unsorted place is not a special case bolted on at the end. Every row
// carries a `SortOrder`, whose first component is 0 for tagged files and 1 for
// `Unknown//Unsorted`, so the unsorted group is the tail of every list and every
// cover wall even when its title would sort first.
//
// §7.4 is the other half: every way in — file picker, folder import, or dropped
// files and folders — still stages through the store's validation, so there is
// no second library and no automatic change to the device.

import SwiftUI
import AppKit
import AVFoundation
import UniformTypeIdentifiers
import DenPodCompanion

// MARK: - What the file says about itself

/// The facts a row needs beyond `Track`'s own fields.
///
/// `Track` is the sync's model and deliberately carries only what the planner
/// needs. A browser also needs the tags and the embedded cover, which live in
/// the file. They are read here, once per content hash, and never written back:
/// §7.3 says the library is the truth, not a second database.
struct TrackFacts: Hashable, Sendable {
    let metadata: TrackMetadata
    let bitrateKbps: Int?

    static let empty = TrackFacts(metadata: TrackMetadata(), bitrateKbps: nil)
}

/// Reads the file's own metadata and artwork.
///
/// §7.5's precedence starts with the file. Nothing here looks a cover up in a
/// database: a missing cover stays a placeholder until a person asks for a
/// lookup, and a cover already in the file is never overwritten.
@MainActor
enum LibraryMedia {
    private static var factsCache: [ContentHash: TrackFacts] = [:]
    private static var artworkCache: [ContentHash: NSImage] = [:]

    /// Test hooks: the caches hold only positive answers (see below), and the
    /// suite resets them between tests.
    static var factsCacheCountForTesting: Int { factsCache.count }
    static var artworkCacheCountForTesting: Int { artworkCache.count }
    static func resetCachesForTesting() {
        factsCache = [:]
        artworkCache = [:]
    }

    /// Where the file is, if this app can reach it.
    ///
    /// A staged file usually carries an absolute path; a device file carries a
    /// path inside the music volume, which only means something with the mount
    /// point in front of it. Both are tried, and `~/Music` is the last resort
    /// for a store that staged a path relative to the user's music folder.
    ///
    /// `sourceURL` is the one exact answer: the Mac file behind a staged track.
    /// `CompanionStore` keeps that map privately today, so the views pass nil
    /// and fall back to the paths below. Exposing it is the one integration
    /// point this reader needs; without it a staged file outside `~/Music` is
    /// shown from its path and lands in `Unknown//Unsorted`, which is honest but
    /// not what §7.5's file-first rule wants.
    static func fileURL(for track: Track, deviceRoot: URL?,
                        sourceURL: URL? = nil) -> URL? {
        let fileManager = FileManager.default

        if let sourceURL, fileManager.fileExists(atPath: sourceURL.path) {
            return sourceURL
        }

        if track.path.hasPrefix("file://"), let url = URL(string: track.path) {
            return fileManager.fileExists(atPath: url.path) ? url : nil
        }

        if track.path.hasPrefix("/") {
            let url = URL(fileURLWithPath: track.path)
            return fileManager.fileExists(atPath: url.path) ? url : nil
        }

        if let deviceRoot {
            let url = deviceRoot.appendingPathComponent(track.path)
            if fileManager.fileExists(atPath: url.path) { return url }
        }

        let home = fileManager.homeDirectoryForCurrentUser
        let homeURL = home.appendingPathComponent(track.path)
        if fileManager.fileExists(atPath: homeURL.path) { return homeURL }

        if let music = fileManager.urls(for: .musicDirectory, in: .userDomainMask).first {
            let name = URL(fileURLWithPath: track.path).lastPathComponent
            let url = music.appendingPathComponent(name)
            if fileManager.fileExists(atPath: url.path) { return url }
        }

        return nil
    }

    /// The tags and average bitrate, from the file first.
    ///
    /// A file this app cannot reach is not rejected: it is reported with empty
    /// metadata, which is exactly the condition §7.5 sends to
    /// `Unknown//Unsorted`. That is a display decision, not a deletion.
    static func facts(for track: Track, deviceRoot: URL?,
                      sourceURL: URL? = nil) async -> TrackFacts {
        if let cached = factsCache[track.contentHash] { return cached }
        let loaded = await loadFacts(for: track, deviceRoot: deviceRoot,
                                     sourceURL: sourceURL)
        // Only a reachable file is cached. A file this read could not reach
        // (the device unmounted, the path moved) is a miss, not a fact, and
        // a static cache must never make a miss permanent: the device may
        // mount a moment later and the same hash must read again.
        if loaded.reachable {
            factsCache[track.contentHash] = loaded.facts
        }
        return loaded.facts
    }

    /// Load a set of tracks with a small concurrency limit.
    ///
    /// The limit matters on a spinning disk: six readers at once make the head
    /// move more than a hundred do, and the result is a library that appears
    /// faster than it is read. Cached tracks are answered without I/O.
    static func allFacts(for tracks: [Track], deviceRoot: URL?,
                         sourceURLs: [ContentHash: URL] = [:]) async -> [ContentHash: TrackFacts] {
        var results: [ContentHash: TrackFacts] = [:]
        var missing: [Track] = []

        for track in tracks {
            if let cached = factsCache[track.contentHash] {
                results[track.contentHash] = cached
            } else {
                missing.append(track)
            }
        }

        let limit = 6
        var start = 0
        while start < missing.count {
            if Task.isCancelled { break }
            let end = min(start + limit, missing.count)
            let chunk = Array(missing[start..<end])

            await withTaskGroup(of: (ContentHash, TrackFacts, Bool).self) { group in
                for track in chunk {
                    group.addTask {
                        let loaded = await loadFacts(
                            for: track,
                            deviceRoot: deviceRoot,
                            sourceURL: sourceURLs[track.contentHash]
                        )
                        return (track.contentHash, loaded.facts, loaded.reachable)
                    }
                }
                for await (hash, facts, reachable) in group {
                    // Misses are never cached (see `facts(for:)`).
                    if reachable {
                        factsCache[hash] = facts
                    }
                    results[hash] = facts
                }
            }

            start = end
        }

        return results
    }

    /// The file's own cover art, or nil. A lookup is never automatic (§7.5).
    ///
    /// Only a found image is cached. There is deliberately no miss cache: a
    /// miss usually means the file was unreachable at that moment (the device
    /// was not mounted), and a static negative cache would hide the cover
    /// forever after — even across a reconnect — because nothing ever asks
    /// again.
    static func artwork(for track: Track, deviceRoot: URL?,
                        sourceURL: URL? = nil) async -> NSImage? {
        if let cached = artworkCache[track.contentHash] { return cached }

        guard let url = fileURL(for: track, deviceRoot: deviceRoot,
                                sourceURL: sourceURL) else {
            return nil
        }

        let asset = AVURLAsset(url: url)
        let items = await allMetadataItems(for: asset)

        for item in items {
            let isArtwork = item.commonKey == .commonKeyArtwork
                || item.identifier == .iTunesMetadataCoverArt
                || item.identifier == .id3MetadataAttachedPicture
            if isArtwork, let data = try? await item.load(.dataValue),
               let image = NSImage(data: data) {
                artworkCache[track.contentHash] = image
                return image
            }
        }

        return nil
    }

    // MARK: Reading the asset

    /// The file's facts and whether the file was reachable at all. The two
    /// are different facts: an unreachable file reports `.empty` for display
    /// but must not be cached as if its emptiness were measured.
    private static func loadFacts(for track: Track, deviceRoot: URL?,
                                  sourceURL: URL? = nil) async -> (facts: TrackFacts, reachable: Bool) {
        guard let url = fileURL(for: track, deviceRoot: deviceRoot,
                                sourceURL: sourceURL) else {
            return (.empty, false)
        }

        let asset = AVURLAsset(url: url)
        let items = await commonMetadataItems(for: asset)

        var title: String?
        var artist: String?
        var album: String?
        var hasArtwork = false

        for item in items {
            if item.commonKey == .commonKeyTitle, title == nil {
                title = try? await item.load(.stringValue)
            } else if item.commonKey == .commonKeyArtist, artist == nil {
                artist = try? await item.load(.stringValue)
            } else if item.commonKey == .commonKeyAlbumName, album == nil {
                album = try? await item.load(.stringValue)
            } else if item.commonKey == .commonKeyArtwork {
                hasArtwork = true
            }
        }

        var bitrate: Int?
        if let audioTracks = try? await asset.loadTracks(withMediaType: .audio),
           let audio = audioTracks.first,
           let rate = try? await audio.load(.estimatedDataRate),
           rate.isFinite, rate > 0 {
            bitrate = Int((rate / 1000).rounded())
        }

        return (TrackFacts(
            metadata: TrackMetadata(
                title: title,
                artist: artist,
                album: album,
                hasEmbeddedCover: hasArtwork
            ),
            bitrateKbps: bitrate
        ), true)
    }

    private static func commonMetadataItems(for asset: AVURLAsset) async -> [AVMetadataItem] {
        (try? await asset.load(.commonMetadata)) ?? []
    }

    /// Common metadata first, then the format-specific tables.
    ///
    /// The second pass is only used for artwork: some containers carry the
    /// cover in an ID3 or iTunes table that AVFoundation does not mirror into
    /// the common keys, and a cover the file already has must not be lost.
    private static func allMetadataItems(for asset: AVURLAsset) async -> [AVMetadataItem] {
        var items = await commonMetadataItems(for: asset)

        if let formats = try? await asset.load(.availableMetadataFormats) {
            for format in formats {
                if let more = try? await asset.loadMetadata(for: format) {
                    items.append(contentsOf: more)
                }
            }
        }

        return items
    }
}

// MARK: - Presentation and import helpers

/// Pure presentation decisions shared by the library wall, the detail page and
/// the menu bar. Keeping them here lets the views agree on wording and import
/// kinds without duplicating the rules in every body.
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

// MARK: - The cover

/// A cover, or the quiet placeholder that stands in for one.
///
/// The square has no corner radius, no shadow and no gradient: it is a print on
/// a white wall. The image is the file's own art (§7.5); a miss is a miss, not
/// an invitation to fetch a different cover.
struct LibraryCoverView: View {
    let track: Track?
    let size: CGFloat

    @Environment(CompanionStore.self) private var store
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var imageKey: ContentHash?
    @State private var image: NSImage?
    @State private var didFinish = false

    private var fetchedCoverByteCount: Int {
        track.flatMap { store.fetchedCovers[$0.contentHash]?.count } ?? 0
    }

    var body: some View {
        ZStack {
            Rectangle()
                .fill(DenPodTheme.hairline.opacity(0.12))

            if let image, imageKey == track?.contentHash {
                Image(nsImage: image)
                    .resizable()
                    .interpolation(.high)
                    .aspectRatio(contentMode: .fill)
            } else {
                Image(systemName: "music.note")
                    .font(.system(size: max(14, size * 0.22), weight: .regular))
                    .foregroundStyle(DenPodTheme.muted.opacity(didFinish ? 0.55 : 0.3))
            }
        }
        .frame(width: size, height: size)
        .clipped()
        .accessibilityLabel(Text(image == nil ? "No cover art" : "Cover art"))
        .task(id: "\(track?.contentHash.hex ?? ""):\(fetchedCoverByteCount):\(store.isFetchingArtwork)") {
            if imageKey != track?.contentHash {
                image = nil
                imageKey = track?.contentHash
            }
            didFinish = false

            guard let track else {
                didFinish = true
                return
            }

            let root = store.monitor.connectedDevice?.mountURL
            let embedded = await LibraryMedia.artwork(for: track, deviceRoot: root)
            guard !Task.isCancelled, imageKey == track.contentHash else { return }
            let artwork = embedded ?? (store.fetchedCovers[track.contentHash]
                ?? store.cachedArtwork(for: track.contentHash)).flatMap { NSImage(data: $0) }
            withAnimation(reduceMotion ? nil : .easeOut(duration: 0.18)) {
                image = artwork
            }
            didFinish = true
        }
    }
}

// MARK: - One row

private struct LibraryRow: Identifiable {
    let id: String
    let selection: LibrarySelection
    let title: String
    let subtitle: String?
    let formatLine: String?
    let isUnsorted: Bool
    let sortOrder: DenPodCompanion.SortOrder
    let coverTrack: Track?
    let trackCount: Int
}

private struct LibraryRowView: View {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var hovering = false
    @Environment(CompanionStore.self) private var store

    let row: LibraryRow
    let density: LibraryDensity
    let accent: Color
    let showFormat: Bool
    let isSelected: Bool
    let onOpen: () -> Void
    let onRemove: () -> Void

    var body: some View {
        Group {
            if density == .covers {
                button
            } else {
                button
                    .denPodSelectionMark(isSelected: isSelected, accent: accent)
            }
        }
    }

    private var button: some View {
        Button(action: onOpen) {
            content
                .contentShape(Rectangle())
        }
        .buttonStyle(DenPodPress(cover: density == .covers))
        .onHover { inside in
            if density == .covers { hovering = inside }
        }
        .contextMenu {
            Button("Open Details", action: onOpen)
            Divider()
            Button(removalLabel, role: .destructive, action: onRemove)
            if isScheduledForRemoval {
                Button("Cancel Pending Removals") {
                    store.cancelPendingDeviceRemovals()
                }
            }
        }
    }

    private var removalLabel: String {
        DenPodLibraryPresentation.removalLabel(for: row.selection) {
            store.isStaged($0)
        }
    }

    private var isScheduledForRemoval: Bool {
        let pending = store.pendingDeviceRemovalPaths
        guard !pending.isEmpty else { return false }
        return row.selection.tracks.contains {
            DenPodLibraryPresentation.isRemovalScheduled($0, pendingPaths: pending)
        }
    }

    @ViewBuilder
    private var content: some View {
        switch density {
        case .compact:
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                titleText()
                if let subtitle = row.subtitle, !subtitle.isEmpty {
                    Text(subtitle)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
                Spacer(minLength: 16)
                if showFormat, let format = row.formatLine {
                    Text(format)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 7)
            .frame(maxWidth: .infinity, alignment: .leading)

        case .standard:
            HStack(spacing: 12) {
                LibraryCoverView(track: row.coverTrack, size: 32)

                VStack(alignment: .leading, spacing: 2) {
                    titleText()
                    if let subtitle = row.subtitle, !subtitle.isEmpty {
                        Text(subtitle)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                }

                Spacer(minLength: 16)

                if showFormat, let format = row.formatLine {
                    Text(format)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 6)
            .frame(maxWidth: .infinity, alignment: .leading)

        case .covers:
            VStack(alignment: .leading, spacing: 8) {
                LibraryCoverView(track: row.coverTrack, size: 150)
                    .shadow(color: .black.opacity(hovering ? 0.15 : 0), radius: 5, y: 3)
                    .offset(y: hovering && !reduceMotion ? -4 : 0)
                    .denPodChange(on: hovering)

                VStack(alignment: .leading, spacing: 2) {
                    titleText(lineLimit: 2)
                    if let subtitle = row.subtitle, !subtitle.isEmpty {
                        Text(subtitle)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                    if showFormat, let format = row.formatLine {
                        Text(format)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                }
                .denPodSelectionMark(isSelected: isSelected, accent: accent)
            }
            .frame(width: 150, alignment: .leading)
        }
    }

    private func titleText(lineLimit: Int = 1) -> some View {
        Text(row.title)
            .font(DenPodTheme.nameFont)
            .foregroundStyle(isSelected ? accent : DenPodTheme.ink)
            .lineLimit(lineLimit)
    }
}

// MARK: - The browser

/// The library wall for one sidebar section.
///
/// The view reads the store and never writes the device. Adding files stages
/// them; the sync control in the chrome is the only thing that writes (§7.6,
/// §7.7). That separation is what keeps the count in the corner honest.
public struct LibraryBrowserView: View {
    public let section: SidebarSection

    @Environment(CompanionStore.self) private var store

    @State private var loadedFacts: [ContentHash: TrackFacts] = [:]
    @State private var isLoadingFacts = false
    @State private var selectedRowID: String?
    @State private var selectedTrackPath: String?
    @State private var selection: LibrarySelection?
    @State private var isInspectorPresented = false
    @State private var isImporterPresented = false
    @State private var importError: String?
    @State private var operationNotice: String?
    @State private var isDropTargeted = false
    @State private var newPlaylistName = ""
    @State private var selectedPlaylistID: String?
    @State private var isRenamingPlaylist = false
    @State private var renamePlaylistText = ""
    @State private var feedURLInput = ""
    @State private var isFetchingFeed = false
    @State private var episodeSearchText = ""
    @State private var isDownloadingAllEpisodes = false
    // §7.1: search is a Mac decision tool (§4.6/§4.11 keep it off the device).
    // `searchText` is what is typed; `debouncedSearchText` is what rows are
    // filtered by, 200 ms behind it, so a 200k-track library (§3.9) is not
    // re-filtered per keystroke. `searchHaystacks` holds each track's folded
    // title/artist/album/filename, rebuilt when facts (re)load — filtering
    // itself never auto-syncs anything (§7.4); it only narrows the wall.
    @State private var searchText = ""
    @State private var debouncedSearchText = ""
    @State private var searchHaystacks: [String: String] = [:]
    /// Timed lyric lines per track row id, loaded on demand when facts
    /// load so lyric phrases can find their song (§7.4: never fetched
    /// silently — only what is already on disk is read).
    @State private var lyricLinesByTrackID: [String: [LyricsLine]] = [:]

    public init(section: SidebarSection) {
        self.section = section
    }

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header

            if let importError {
                Text(importError)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.horizontal, 28)
                    .padding(.top, 8)
            }

            if let notice = headerNotice, notice != importError {
                Text(notice)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.horizontal, 28)
                    .padding(.top, 6)
            }

            if !store.pendingDeviceRemovalPaths.isEmpty {
                pendingRemovalBanner
                    .transition(.opacity)
            }

            if section == .playlists {
                playlistsWorkspace
            } else if section == .podcasts {
                podcastsWorkspace
            } else if sectionTracks.isEmpty {
                emptyState
            } else if isLoadingFacts {
                loadingState
            } else if isSearching && displayedRows.isEmpty {
                noResultsState
            } else if !sectionTracks.isEmpty {
                list
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
        .onDrop(of: [.fileURL], isTargeted: $isDropTargeted) { providers in
            handleDrop(providers)
        }
        .overlay {
            if isDropTargeted {
                dropOverlay
                    .transition(.opacity.combined(with: .scale(scale: 0.985)))
            }
        }
        .denPodChange(on: isDropTargeted)
        .denPodChange(on: store.pendingDeviceRemovalPaths.isEmpty)
        .task(id: sectionTracks) {
            await loadFacts()
        }
        .task(id: searchText) {
            // Debounce: only the settled text reaches `displayedRows`.
            try? await Task.sleep(nanoseconds: 200_000_000)
            guard !Task.isCancelled else { return }
            debouncedSearchText = searchText
                .trimmingCharacters(in: .whitespacesAndNewlines)
        }
        .fileImporter(
            isPresented: $isImporterPresented,
            allowedContentTypes: Self.audioContentTypes,
            allowsMultipleSelection: true
        ) { result in
            switch result {
            case .success(let urls):
                guard !urls.isEmpty else { return }
                importError = nil
                operationNotice = nil
                Task { await store.addURLs(urls, kind: importKind) }
            case .failure(let error):
                importError = "Could not add files: \(error.localizedDescription)"
            }
        }
        .inspector(isPresented: $isInspectorPresented) {
            inspectorContent
                .denPodArrival(on: selectedRowID)
                .inspectorColumnWidth(min: 320, ideal: 400, max: 520)
        }
        .onChange(of: section) { _, _ in
            selectedTrackPath = selection?.primaryTrack?.path
            selectedRowID = nil
            selection = nil
            isInspectorPresented = false
            importError = nil
            operationNotice = nil
            searchText = ""
            debouncedSearchText = ""
            episodeSearchText = ""
            isRenamingPlaylist = false
            isDropTargeted = false
        }
    }

    private var headerNotice: String? {
        operationNotice ?? store.artworkStatusMessage
    }

    private var pendingRemovalBanner: some View {
        let count = store.pendingDeviceRemovalPaths.count
        return HStack(spacing: 10) {
            Image(systemName: "trash")
                .foregroundStyle(DenPodTheme.roomEmpty)
                .accessibilityHidden(true)
            Text("\(count) device \(count == 1 ? "item" : "items") scheduled for removal on the next sync.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.ink)

            Spacer(minLength: 12)

            Button("Cancel Pending Removals") {
                store.cancelPendingDeviceRemovals()
                operationNotice = "Pending device removals cancelled."
            }
            .buttonStyle(.glass)
            .controlSize(.small)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 8)
        .background(DenPodTheme.surface)
        .denPodBlockHairline()
    }

    private var dropOverlay: some View {
        RoundedRectangle(cornerRadius: 12)
            .stroke(store.accent.color,
                    style: StrokeStyle(lineWidth: 2, dash: [7, 5]))
            .padding(10)
            .overlay {
                Text("Drop audio files or folders to add")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .padding(.horizontal, 16)
                    .padding(.vertical, 9)
                    .background(DenPodTheme.surface, in: Capsule())
            }
            .allowsHitTesting(false)
    }

    // MARK: Header

    private var header: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .center, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text(section.title)
                        .font(DenPodTheme.displayFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Text(headerSubtitle)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                Spacer(minLength: 16)

                HStack(spacing: 8) {
                    if supportsAudioImport {
                        addMenu
                    }
                    if supportsArtworkTools {
                        artworkControls
                        lyricsControls
                    }
                }
            }
            .padding(.horizontal, 28)
            .padding(.top, 28)
            .padding(.bottom, 14)

            if supportsSearch && !sectionTracks.isEmpty {
                searchField
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var supportsArtworkTools: Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks:
            return true
        case .playlists, .games, .history, .discover, .settings, .updatesAndRepair:
            return false
        }
    }

    private var addMenu: some View {
        Menu {
            Button {
                isImporterPresented = true
            } label: {
                Label("Add Audio Files…", systemImage: "doc.badge.plus")
            }

            Button {
                presentAddFolderPanel()
            } label: {
                Label("Add Folder…", systemImage: "folder.badge.plus")
            }

            if !store.recentFolders.isEmpty {
                Section("Recent Folders") {
                    ForEach(store.recentFolders.prefix(6), id: \.self) { path in
                        Button(URL(fileURLWithPath: path).lastPathComponent.isEmpty
                               ? path
                               : URL(fileURLWithPath: path).lastPathComponent) {
                            let url = DenPodDroppedFileURLs.fileURL(fromString: path)
                                ?? URL(fileURLWithPath: path)
                            Task { @MainActor in
                                importError = nil
                                operationNotice = nil
                                await store.addURLs([url], kind: importKind)
                            }
                        }
                        .help(path)
                    }
                }
            }
        } label: {
            Label("Add", systemImage: "plus")
                .font(DenPodTheme.infoFont)
        }
        .buttonStyle(.glass)
        .help("Add audio files or a folder to the library")
    }

    @ViewBuilder
    private var artworkControls: some View {
        if store.isFetchingArtwork {
            HStack(spacing: 6) {
                ProgressView()
                    .controlSize(.small)
                if let progress = store.artworkBatchProgress {
                    ProgressView(value: min(max(progress.fractionCompleted, 0), 1))
                        .frame(width: 64)
                    Text("\(progress.completedAlbums)/\(progress.totalAlbums)")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
                Button("Cancel") {
                    store.cancelArtworkFetch()
                }
                .buttonStyle(.glass)
                .controlSize(.small)
                .help("Cancel fetching cover art")
            }
            .help("Fetching missing cover art…")
        } else {
            Button {
                operationNotice = nil
                Task { @MainActor in
                    await store.fetchMissingArtwork()
                }
            } label: {
                Label("Fetch Missing Artwork", systemImage: "photo.on.rectangle.angled")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .disabled(store.isSyncing)
            .help("Look up cover art for tracks that have none")
        }
    }

    private var lyricsTargetTracks: [Track] {
        if let selection {
            return selection.tracks.filter { store.isStaged($0) }
        }
        return sectionTracks.filter { store.isStaged($0) }
    }

    @ViewBuilder
    private var lyricsControls: some View {
        if store.isFetchingLyrics {
            HStack(spacing: 6) {
                ProgressView()
                    .controlSize(.small)
                Text("Fetching Lyrics…")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
            .help("Looking up lyrics…")
        } else {
            Button {
                operationNotice = nil
                let tracks = lyricsTargetTracks
                guard !tracks.isEmpty else { return }
                Task { @MainActor in
                    let count = await store.fetchLyrics(for: tracks)
                    if count > 0 {
                        operationNotice = "Fetched lyrics for \(count) track\(count == 1 ? "" : "s")."
                    } else {
                        operationNotice = store.statusMessage ?? "No lyrics were found."
                    }
                }
            } label: {
                Label("Fetch Lyrics", systemImage: "text.quote")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .disabled(lyricsTargetTracks.isEmpty || store.isSyncing)
            .help("Look up timed lyrics for the selected or staged tracks")
        }
    }

    @MainActor
    private func presentAddFolderPanel() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = true
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.prompt = "Add Folder"
        panel.message = "Choose folders to add audio files from."
        guard panel.runModal() == .OK else { return }
        let urls = panel.urls
        guard !urls.isEmpty else { return }
        importError = nil
        operationNotice = nil
        Task { @MainActor in
            await store.addURLs(urls, kind: importKind)
        }
    }

    private func handleDrop(_ providers: [NSItemProvider]) -> Bool {
        DenPodDropHandler.importDropped(
            providers: providers,
            kind: importKind,
            into: store
        ) { message in
            importError = message
        }
    }

    /// Search is offered in every section whose rows come from tracks.
    /// Playlists have their own workspace (and no rows to filter here);
    /// Settings and Updates never reach this view.
    private var supportsSearch: Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks, .games:
            return true
        case .playlists, .history, .discover, .settings, .updatesAndRepair:
            return false
        }
    }

    private var searchField: some View {
        HStack(spacing: 8) {
            Image(systemName: "magnifyingglass")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)

            TextField(searchPlaceholder, text: $searchText)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .accessibilityLabel(searchPlaceholder)

            if !searchText.isEmpty {
                Button {
                    searchText = ""
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .foregroundStyle(DenPodTheme.muted)
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Clear search")
                .help("Clear search")
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 7)
        .frame(maxWidth: 420, alignment: .leading)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
        .padding(.horizontal, 28)
        .padding(.bottom, 12)
    }

    private var isSearching: Bool {
        !LibrarySearch.tokens(debouncedSearchText).isEmpty
    }

    private var searchPlaceholder: String {
        section == .tracks ? "Search tracks or lyrics"
            : "Search \(section.title.lowercased())"
    }

    private var headerSubtitle: String {
        if isLoadingFacts { return "Reading library…" }

        switch section {
        case .albums: return denPodCountText(displayedRows.count, singular: "album")
        case .artists: return denPodCountText(displayedRows.count, singular: "artist")
        case .tracks: return denPodCountText(displayedRows.count, singular: "track")
        case .podcasts:
            let feedCount = store.podcastFeeds.count
            if feedCount > 0 {
                return "\(denPodCountText(feedCount, singular: "feed")) · \(denPodCountText(displayedRows.count, singular: "episode"))"
            }
            return denPodCountText(displayedRows.count, singular: "podcast")
        case .audiobooks: return denPodCountText(displayedRows.count, singular: "audiobook")
        case .playlists: return denPodCountText(store.playlists.count, singular: "playlist")
        case .games: return denPodCountText(displayedRows.count, singular: "game")
        case .settings, .updatesAndRepair, .history, .discover: return ""
        }
    }

    // MARK: Empty and loading

    private var emptyState: some View {
        VStack(spacing: 18) {
            VinylRoomView(state: .empty, accent: store.accent, size: 96)

            VStack(spacing: 6) {
                Text(emptyTitle)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text(emptyMessage)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 380)

                // A device on the USB bus with no mounted volume (sync
                // mode, Service Mode, or DFU) is not an empty library: say
                // what state it is in and where its actions live, instead
                // of dead-ending every section (§7.6).
                if let guidance = store.attachedDeviceGuidance {
                    Text(guidance)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .multilineTextAlignment(.center)
                        .frame(maxWidth: 420)

                    Button("Open Updates & Repair") {
                        store.selectedSection = .updatesAndRepair
                    }
                    .buttonStyle(.glass)
                }
            }

            if supportsAudioImport {
                HStack(spacing: 10) {
                    Button {
                        isImporterPresented = true
                    } label: {
                        Label("Add Audio Files…", systemImage: "plus")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)

                    Button {
                        presentAddFolderPanel()
                    } label: {
                        Label("Add Folder…", systemImage: "folder.badge.plus")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                }
                .padding(.top, 2)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    // MARK: Playlists & Podcasts

    // MARK: - Playlists

    private var effectivePlaylist: DenPodPlaylist? {
        if let selectedPlaylistID,
           let selected = store.playlists.first(where: { $0.id == selectedPlaylistID }) {
            return selected
        }
        return store.playlists.first
    }

    private var playlistsWorkspace: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(spacing: 10) {
                TextField("New playlist name", text: $newPlaylistName)
                    .textFieldStyle(.roundedBorder)
                    .frame(maxWidth: 260)

                Button("Create Playlist") {
                    createPlaylist()
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(newPlaylistName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)

                Button {
                    presentImportPlaylistPanel()
                } label: {
                    Label("Import M3U…", systemImage: "square.and.arrow.down")
                }
                .buttonStyle(.glass)

                Spacer()

                if store.settingsAndPlaylistsDirty {
                    Label("Unsaved changes", systemImage: "exclamationmark.circle")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .help("Settings and playlist edits are written on the next sync.")
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 14)

            if store.playlists.isEmpty {
                emptyPlaylistsState
            } else {
                HStack(spacing: 0) {
                    playlistSidebar
                        .frame(width: 220)
                    Divider()
                    playlistEditor
                        .frame(maxWidth: .infinity, maxHeight: .infinity,
                               alignment: .topLeading)
                }
            }
        }
        .onAppear {
            if selectedPlaylistID == nil {
                selectedPlaylistID = store.playlists.first?.id
            }
        }
        .onChange(of: store.playlists) { _, newPlaylists in
            if !newPlaylists.contains(where: { $0.id == selectedPlaylistID }) {
                selectedPlaylistID = newPlaylists.first?.id
            }
        }
    }

    private var emptyPlaylistsState: some View {
        VStack(spacing: 10) {
            Text("No playlists yet")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Create one above or import an .m3u file. Playlists sync to /Playlists/*.m3u on the DenPod.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 420)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    private var playlistSidebar: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 2) {
                ForEach(store.playlists) { playlist in
                    let isSelected = effectivePlaylist?.id == playlist.id
                    Button {
                        selectedPlaylistID = playlist.id
                        isRenamingPlaylist = false
                        operationNotice = nil
                    } label: {
                        HStack(spacing: 8) {
                            Rectangle()
                                .fill(isSelected ? store.accent.color : Color.clear)
                                .frame(width: 3)
                            VStack(alignment: .leading, spacing: 2) {
                                Text(playlist.name)
                                    .font(DenPodTheme.nameFont)
                                    .foregroundStyle(isSelected
                                                     ? store.accent.color
                                                     : DenPodTheme.ink)
                                    .lineLimit(1)
                                Text(denPodCountText(playlist.trackPaths.count,
                                                     singular: "track"))
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            Spacer(minLength: 4)
                        }
                        .padding(.vertical, 6)
                        .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                }
            }
            .padding(.vertical, 10)
            .padding(.horizontal, 8)
        }
    }

    @ViewBuilder
    private var playlistEditor: some View {
        if let playlist = effectivePlaylist {
            playlistEditorBody(playlist)
        } else {
            Text("Select a playlist")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        }
    }

    private func playlistEditorBody(_ playlist: DenPodPlaylist) -> some View {
        let availablePaths = availablePlaylistPaths(for: playlist)

        return VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .center, spacing: 10) {
                if isRenamingPlaylist {
                    TextField("Playlist name", text: $renamePlaylistText)
                        .textFieldStyle(.roundedBorder)
                        .frame(maxWidth: 240)
                    Button("Save") {
                        commitPlaylistRename(playlist)
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
                    .disabled(renamePlaylistText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    Button("Cancel") {
                        isRenamingPlaylist = false
                    }
                    .buttonStyle(.glass)
                } else {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(playlist.name)
                            .font(DenPodTheme.headingFont)
                            .foregroundStyle(DenPodTheme.ink)
                        Text(denPodCountText(playlist.trackPaths.count, singular: "track"))
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    Spacer()
                    Button("Rename") {
                        renamePlaylistText = playlist.name
                        isRenamingPlaylist = true
                    }
                    .buttonStyle(.glass)

                    Button {
                        presentExportPlaylistPanel(playlist)
                    } label: {
                        Label("Export M3U…", systemImage: "square.and.arrow.up")
                    }
                    .buttonStyle(.glass)

                    Button("Delete", role: .destructive) {
                        deletePlaylist(playlist)
                    }
                    .buttonStyle(.glass)
                }
            }

            HStack(spacing: 10) {
                Menu {
                    if availablePaths.isEmpty {
                        Text("No tracks available")
                    } else {
                        ForEach(availablePaths, id: \.self) { path in
                            Button(path) {
                                store.addTrack(path, toPlaylistID: playlist.id)
                            }
                        }
                    }
                } label: {
                    Label("Add Track", systemImage: "plus")
                }
                .buttonStyle(.glass)
                .disabled(availablePaths.isEmpty)

                Spacer()

                if store.settingsAndPlaylistsDirty {
                    Text("Unsaved edits — sync to write settings and playlists to the device.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            if playlist.trackPaths.isEmpty {
                Text("Empty playlist. Use Add Track or import an M3U file.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.top, 8)
                Spacer()
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 4) {
                        ForEach(Array(playlist.trackPaths.enumerated()), id: \.offset) { index, path in
                            playlistTrackRow(playlist: playlist, index: index, path: path)
                        }
                    }
                    .padding(.bottom, 12)
                }
            }
        }
        .padding(18)
    }

    private func availablePlaylistPaths(for playlist: DenPodPlaylist) -> [String] {
        let existing = Set(playlist.trackPaths.map { SyncPlanner.foldedDevicePath($0) })
        return Array(Set(store.libraryTracks.map(\.path)))
            .filter { !existing.contains(SyncPlanner.foldedDevicePath($0)) }
            .sorted()
    }

    private func playlistTrackRow(playlist: DenPodPlaylist, index: Int,
                                  path: String) -> some View {
        HStack(spacing: 8) {
            VStack(alignment: .leading, spacing: 2) {
                Text(URL(fileURLWithPath: path).deletingPathExtension().lastPathComponent)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Text(path)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }

            Spacer(minLength: 8)

            Button {
                store.moveTrack(inPlaylistID: playlist.id, from: index, to: index - 1)
            } label: {
                Image(systemName: "arrow.up")
            }
            .buttonStyle(.plain)
            .disabled(index == 0)
            .help("Move track up")

            Button {
                store.moveTrack(inPlaylistID: playlist.id, from: index, to: index + 1)
            } label: {
                Image(systemName: "arrow.down")
            }
            .buttonStyle(.plain)
            .disabled(index >= playlist.trackPaths.count - 1)
            .help("Move track down")

            Button {
                store.removeTrack(at: index, fromPlaylistID: playlist.id)
            } label: {
                Image(systemName: "minus.circle")
            }
            .buttonStyle(.plain)
            .help("Remove track from playlist")
        }
        .padding(.vertical, 4)
    }

    private func createPlaylist() {
        let name = newPlaylistName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return }
        importError = nil
        operationNotice = nil
        store.addPlaylist(name: name)
        if let created = store.playlists.first(where: {
            $0.name.caseInsensitiveCompare(name) == .orderedSame
        }) {
            selectedPlaylistID = created.id
            operationNotice = "Created playlist \(created.name)."
        } else {
            importError = "A playlist named \(name) already exists or the name is invalid."
        }
        newPlaylistName = ""
    }

    private func commitPlaylistRename(_ playlist: DenPodPlaylist) {
        let newName = renamePlaylistText.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !newName.isEmpty else {
            importError = "Enter a playlist name."
            return
        }
        if newName == playlist.name {
            isRenamingPlaylist = false
            return
        }
        importError = nil
        operationNotice = nil
        let before = store.playlists
        let result = store.renamePlaylist(id: playlist.id, to: newName)
        let after = store.playlists
        if after != before {
            if let renamed = after.first(where: {
                $0.name.caseInsensitiveCompare(newName) == .orderedSame
            }) {
                selectedPlaylistID = renamed.id
            }
            isRenamingPlaylist = false
            operationNotice = "Renamed playlist to \(newName)."
        } else {
            importError = result.flatMap { $0.isEmpty ? nil : $0 }
                ?? "Could not rename playlist to \(newName)."
        }
    }

    private func deletePlaylist(_ playlist: DenPodPlaylist) {
        store.deletePlaylist(id: playlist.id)
        if selectedPlaylistID == playlist.id {
            selectedPlaylistID = store.playlists.first?.id
        }
        isRenamingPlaylist = false
        operationNotice = "Deleted playlist \(playlist.name)."
    }

    @MainActor
    private func presentImportPlaylistPanel() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        var types: [UTType] = []
        for ext in ["m3u", "m3u8"] {
            if let type = UTType(filenameExtension: ext) {
                types.append(type)
            }
        }
        if types.isEmpty { types = [.plainText] }
        panel.allowedContentTypes = types
        panel.prompt = "Import Playlist"
        panel.message = "Choose an .m3u or .m3u8 playlist to import."
        guard panel.runModal() == .OK, let url = panel.url else { return }
        importError = nil
        operationNotice = nil
        let before = store.playlists
        let result = store.importPlaylistM3U(from: url)
        let after = store.playlists
        let expectedName = url.deletingPathExtension().lastPathComponent
        if after != before {
            let imported = after.first(where: {
                $0.name.caseInsensitiveCompare(expectedName) == .orderedSame
            }) ?? after.first(where: { !before.contains($0) })
            if let imported {
                selectedPlaylistID = imported.id
                operationNotice = "Imported \(imported.name)."
            } else {
                operationNotice = "Imported playlist."
            }
        } else if let result, !result.isEmpty {
            importError = result
        } else {
            importError = "No playlists were imported from \(url.lastPathComponent)."
        }
    }

    @MainActor
    private func presentExportPlaylistPanel(_ playlist: DenPodPlaylist) {
        guard let content = store.exportPlaylistM3U(id: playlist.id) else {
            importError = "Could not export playlist \(playlist.name)."
            return
        }
        let panel = NSSavePanel()
        if let type = UTType(filenameExtension: "m3u") {
            panel.allowedContentTypes = [type]
        } else {
            panel.allowedContentTypes = [.plainText]
        }
        panel.nameFieldStringValue = "\(playlist.name).m3u"
        panel.prompt = "Export M3U"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try content.write(to: url, atomically: true, encoding: .utf8)
            operationNotice = "Exported \(url.lastPathComponent)."
        } catch {
            importError = "Could not export playlist: \(error.localizedDescription)"
        }
    }

    // MARK: - Podcasts

    private var podcastsWorkspace: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                podcastsBar

                if sectionTracks.isEmpty && store.podcastFeeds.isEmpty {
                    emptyState
                        .frame(maxWidth: .infinity, minHeight: 320)
                } else if isLoadingFacts && !sectionTracks.isEmpty {
                    loadingState
                        .frame(minHeight: 120)
                } else if !sectionTracks.isEmpty {
                    VStack(alignment: .leading, spacing: 8) {
                        Text("Library Podcasts")
                            .font(DenPodTheme.headingFont)
                            .foregroundStyle(DenPodTheme.ink)

                        if isSearching && displayedRows.isEmpty {
                            noResultsState
                        } else {
                            ForEach(displayedRows) { row in
                                LibraryRowView(
                                    row: row,
                                    density: .compact,
                                    accent: store.accent.color,
                                    showFormat: store.showFormatAndBitrate,
                                    isSelected: isSelected(row),
                                    onOpen: { open(row) },
                                    onRemove: { remove(row) }
                                )
                            }
                        }
                    }
                    .padding(.horizontal, 28)
                }
            }
            .padding(.bottom, 24)
        }
    }

    private var podcastsBar: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 10) {
                TextField("Podcast RSS feed URL (https://…)", text: $feedURLInput)
                    .textFieldStyle(.roundedBorder)
                    .frame(maxWidth: 420)

                Button(isFetchingFeed ? "Fetching…" : "Add Feed") {
                    addFeedFromInput()
                }
                .buttonStyle(.glass)
                .disabled(feedURLInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || isFetchingFeed)
            }

            HStack(spacing: 8) {
                Button {
                    operationNotice = nil
                    Task { @MainActor in
                        await store.refreshPodcastFeeds()
                    }
                } label: {
                    if store.isRefreshingPodcasts {
                        HStack(spacing: 6) {
                            ProgressView().controlSize(.small)
                            Text("Refreshing…")
                        }
                    } else {
                        Label("Refresh All", systemImage: "arrow.clockwise")
                    }
                }
                .buttonStyle(.glass)
                .disabled(store.podcastFeeds.isEmpty || store.isRefreshingPodcasts || store.isSyncing)

                Button {
                    presentImportOPMLPanel()
                } label: {
                    Label("Import OPML…", systemImage: "square.and.arrow.down")
                }
                .buttonStyle(.glass)

                Button {
                    presentExportOPMLPanel()
                } label: {
                    Label("Export OPML…", systemImage: "square.and.arrow.up")
                }
                .buttonStyle(.glass)
                .disabled(store.podcastFeeds.isEmpty)

                Button {
                    downloadAllNewEpisodes()
                } label: {
                    if isDownloadingAllEpisodes {
                        HStack(spacing: 6) {
                            ProgressView().controlSize(.small)
                            Text("Downloading…")
                        }
                    } else {
                        Label("Download All New", systemImage: "arrow.down.circle")
                    }
                }
                .buttonStyle(.glass)
                .disabled(store.podcastFeeds.isEmpty || isDownloadingAllEpisodes
                          || store.isRefreshingPodcasts || store.isSyncing)
            }

            if let status = store.statusMessage, !status.isEmpty {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if !store.podcastFeeds.isEmpty {
                HStack(spacing: 8) {
                    Image(systemName: "magnifyingglass")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .accessibilityHidden(true)
                    TextField("Search episodes", text: $episodeSearchText)
                        .textFieldStyle(.plain)
                        .font(DenPodTheme.infoFont)
                    if !episodeSearchText.isEmpty {
                        Button {
                            episodeSearchText = ""
                        } label: {
                            Image(systemName: "xmark.circle.fill")
                                .foregroundStyle(DenPodTheme.muted)
                        }
                        .buttonStyle(.plain)
                        .accessibilityLabel("Clear episode search")
                    }
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 7)
                .frame(maxWidth: 420, alignment: .leading)
                .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
                .overlay {
                    RoundedRectangle(cornerRadius: 8)
                        .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
                }

                ForEach(store.podcastFeeds) { feed in
                    podcastFeedCard(feed)
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.top, 14)
    }

    private func filteredEpisodes(in feed: PodcastFeed) -> [PodcastEpisode] {
        let query = episodeSearchText.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !query.isEmpty else { return feed.episodes }
        if feed.title.localizedCaseInsensitiveContains(query) {
            return feed.episodes
        }
        return feed.episodes.filter { episode in
            episode.title.localizedCaseInsensitiveContains(query)
                || (episode.publishedDateText?.localizedCaseInsensitiveContains(query) ?? false)
        }
    }

    private func podcastFeedCard(_ feed: PodcastFeed) -> some View {
        let episodes = filteredEpisodes(in: feed)
        let query = episodeSearchText.trimmingCharacters(in: .whitespacesAndNewlines)

        return VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(feed.title)
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)
                    HStack(spacing: 6) {
                        Text(denPodCountText(feed.episodes.count, singular: "episode"))
                        Text("·")
                        Text(feed.feedURL.host ?? feed.feedURL.absoluteString)
                    }
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
                }
                Spacer()
            }

            if !episodes.isEmpty {
                Divider().background(DenPodTheme.hairline.opacity(0.6))
                ForEach(episodes) { episode in
                    podcastEpisodeRow(episode)
                }
            } else if feed.episodes.isEmpty {
                Text("No episodes in this feed.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else if !query.isEmpty {
                Text("No episodes match \u{201C}\(query)\u{201D}.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 12))
        .overlay {
            RoundedRectangle(cornerRadius: 12)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    private func podcastEpisodeRow(_ episode: PodcastEpisode) -> some View {
        let isDownloading = store.downloadingEpisodeIDs.contains(episode.id)
        let isDownloaded = store.isPodcastEpisodeDownloaded(episode)

        return HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text(episode.title)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(2)
                HStack(spacing: 8) {
                    if let duration = episode.durationSeconds {
                        Text("\(duration / 60)m \(duration % 60)s")
                            .font(.caption2)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    if let date = episode.publishedDateText, !date.isEmpty {
                        Text(date)
                            .font(.caption2)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                    if isDownloaded {
                        Label("Downloaded", systemImage: "checkmark.circle.fill")
                            .font(.caption2)
                            .foregroundStyle(DenPodTheme.roomSync)
                    }
                }
            }

            Spacer(minLength: 12)

            Button(isDownloaded
                   ? "Downloaded"
                   : (isDownloading ? "Downloading…" : "Download & Stage")) {
                Task { @MainActor in
                    await store.downloadAndStagePodcastEpisode(episode)
                }
            }
            .buttonStyle(.glass)
            .disabled(isDownloading || isDownloaded)
        }
        .padding(.vertical, 4)
    }

    private func addFeedFromInput() {
        let raw = feedURLInput.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let url = URL(string: raw),
              let scheme = url.scheme?.lowercased(),
              scheme == "http" || scheme == "https",
              url.host != nil,
              !isFetchingFeed else {
            importError = "Enter a valid podcast RSS URL."
            return
        }
        importError = nil
        operationNotice = nil
        isFetchingFeed = true
        Task { @MainActor in
            defer { isFetchingFeed = false }
            do {
                let feed = try await PodcastFeedClient().fetchFeed(url: url)
                if let index = store.podcastFeeds.firstIndex(where: {
                    $0.feedURL == feed.feedURL
                }) {
                    store.podcastFeeds[index] = feed
                    operationNotice = "Updated \(feed.title)."
                } else {
                    store.podcastFeeds.append(feed)
                    operationNotice = "Added \(feed.title)."
                }
                feedURLInput = ""
            } catch {
                importError = "Could not add feed: \(error.localizedDescription)"
            }
        }
    }

    private func downloadAllNewEpisodes() {
        guard !isDownloadingAllEpisodes else { return }
        importError = nil
        operationNotice = nil
        isDownloadingAllEpisodes = true
        Task { @MainActor in
            defer { isDownloadingAllEpisodes = false }
            let count = await store.downloadAllNewPodcastEpisodes()
            if count > 0 {
                operationNotice = "Downloaded \(count) new episode\(count == 1 ? "" : "s")."
            } else {
                operationNotice = store.statusMessage ?? "No new episodes to download."
            }
        }
    }

    @MainActor
    private func presentImportOPMLPanel() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        var types: [UTType] = [.xml]
        if let opml = UTType(filenameExtension: "opml") {
            types.insert(opml, at: 0)
        }
        panel.allowedContentTypes = types
        panel.prompt = "Import OPML"
        panel.message = "Choose an OPML file exported from another podcast app."
        guard panel.runModal() == .OK, let url = panel.url else { return }
        importError = nil
        operationNotice = nil
        Task { @MainActor in
            let message = await store.importPodcastOPML(from: url)
            if !message.isEmpty {
                if message.localizedCaseInsensitiveContains("could not")
                    || message.localizedCaseInsensitiveContains("failed")
                    || message.localizedCaseInsensitiveContains("error") {
                    importError = message
                } else {
                    operationNotice = message
                }
            }
        }
    }

    @MainActor
    private func presentExportOPMLPanel() {
        let content = store.exportPodcastOPML()
        guard !content.isEmpty else {
            importError = "No podcast feeds to export."
            return
        }
        let panel = NSSavePanel()
        if let opml = UTType(filenameExtension: "opml") {
            panel.allowedContentTypes = [opml]
        } else {
            panel.allowedContentTypes = [.xml]
        }
        panel.nameFieldStringValue = "DenPod Podcasts.opml"
        panel.prompt = "Export OPML"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try content.write(to: url, atomically: true, encoding: .utf8)
            operationNotice = "Exported podcast subscriptions to \(url.lastPathComponent)."
        } catch {
            importError = "Could not export OPML: \(error.localizedDescription)"
        }
    }

    /// The library has tracks but the settled query matches none of them.
    /// Distinct from `emptyState`: nothing is wrong with the library, and
    /// clearing the search brings every row back.
    private var noResultsState: some View {
        VStack(spacing: 6) {
            Text("No matches for \u{201C}\(debouncedSearchText)\u{201D}")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("No track, artist or album in \(section.title.lowercased()) matches. Search covers titles, artists, albums and file names in the library.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 380)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    private var loadingState: some View {
        VStack(spacing: 8) {
            Text("Reading library…")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    private var emptyTitle: String {
        switch section {
        case .albums: return "No albums yet"
        case .artists: return "No artists yet"
        case .tracks: return "No tracks yet"
        case .podcasts: return "No podcasts yet"
        case .audiobooks: return "No audiobooks yet"
        case .playlists: return "No playlists yet"
        case .games: return "No games yet"
        case .settings, .updatesAndRepair, .history, .discover: return "Nothing here"
        }
    }

    private var emptyMessage: String {
        switch section {
        case .albums:
            return "Add audio files and they will be sorted by artist. Files with no metadata go to Unknown//Unsorted, last."
        case .artists:
            return "Add audio files and they will be grouped by artist. Unknown//Unsorted stays at the end."
        case .tracks:
            return "Add audio files and they will be listed here. Files with no metadata go to Unknown//Unsorted, last."
        case .podcasts:
            return "Add a podcast RSS feed above, import an OPML file, or add audio files as podcasts and they will be kept together."
        case .audiobooks:
            return "Add audio files as audiobooks and they will be kept together."
        case .playlists:
            return "Playlists are kept on the device. The companion does not make a second library."
        case .games:
            return "Games arrive with a device sync."
        case .settings, .updatesAndRepair, .history, .discover:
            return ""
        }
    }

    // MARK: The list

    /// The lyric snippet for a row when a search matched via lyrics:
    /// `♪ 1:24 · "matched lyric line"`, or nil when the row did not match
    /// through its lyrics.
    private func lyricSnippet(for row: LibraryRow) -> String? {
        guard isSearching else { return nil }
        let query = debouncedSearchText
        for track in row.selection.tracks {
            let trackID = DenPodLibraryRowIdentity.trackID(for: track)
            guard let lines = lyricLinesByTrackID[trackID], !lines.isEmpty
            else { continue }
            if let match = LibrarySearch.matchingLyricLine(query: query, in: lines) {
                let stamp = DenPodLyrics.formatTimestamp(match.timeMilliseconds)
                return "♪ \(stamp) · \"\(match.text)\""
            }
        }
        return nil
    }

    @ViewBuilder
    private func rowWithLyricSnippet(_ row: LibraryRow) -> some View {
        let snippet = lyricSnippet(for: row)
        VStack(alignment: .leading, spacing: 0) {
            LibraryRowView(
                row: row,
                density: store.density,
                accent: store.accent.color,
                showFormat: store.showFormatAndBitrate,
                isSelected: isSelected(row),
                onOpen: { open(row) },
                onRemove: { remove(row) }
            )
            if let snippet {
                Text(snippet)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
                    .padding(.horizontal, 28)
                    .padding(.bottom, 4)
            }
        }
    }

    @ViewBuilder
    private var list: some View {
        switch store.density {
        case .compact, .standard:
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 0) {
                    ForEach(displayedRows) { row in
                        rowWithLyricSnippet(row)
                    }
                }
                .padding(.top, 8)
                .padding(.bottom, 24)
            }

        case .covers:
            ScrollView {
                LazyVGrid(
                    columns: [GridItem(.adaptive(minimum: 168), spacing: 24, alignment: .leading)],
                    alignment: .leading,
                    spacing: 28
                ) {
                    ForEach(displayedRows) { row in
                        rowWithLyricSnippet(row)
                    }
                }
                .padding(.horizontal, 28)
                .padding(.top, 20)
                .padding(.bottom, 28)
            }
        }
    }

    // MARK: Rows

    private var sectionTracks: [Track] {
        guard let kind = DenPodLibraryPresentation.sectionKind(for: section) else {
            return []
        }
        return store.libraryTracks.filter { $0.kind == kind }
    }

    private var rows: [LibraryRow] {
        switch section {
        case .albums, .podcasts, .audiobooks:
            return groupedRows(by: .album)
        case .artists:
            return groupedRows(by: .artist)
        case .tracks, .games:
            return trackRows
        case .playlists, .settings, .updatesAndRepair, .history, .discover:
            return []
        }
    }

    /// The rows the wall shows: `rows` narrowed by the settled search, or
    /// `rows` themselves when no search is active. A group row (album,
    /// artist) survives whole when any member track matches, and the row's
    /// own title/subtitle count too — so "unknown" still finds the
    /// `Unknown//Unsorted` tail, whose member files carry only filenames.
    /// Filtering only: selection, removal and staging below operate on the
    /// same `LibrarySelection` values as the unfiltered wall (§7.4).
    private var displayedRows: [LibraryRow] {
        guard isSearching else { return rows }

        let query = debouncedSearchText
        return rows.filter { row in
            let rowText = LibrarySearch.haystack(
                title: row.title,
                artist: row.subtitle,
                album: nil,
                filename: nil)
            if LibrarySearch.matches(query: query, haystack: rowText) {
                return true
            }
            return row.selection.tracks.contains { track in
                LibrarySearch.matches(
                    query: query,
                    haystack: searchHaystacks[
                        DenPodLibraryRowIdentity.trackID(for: track)] ?? "")
            }
        }
    }

    private enum Grouping {
        case album
        case artist
    }

    private struct GroupKey: Hashable {
        let isUnsorted: Bool
        let artist: String
        let album: String
    }

    private func groupedRows(by grouping: Grouping) -> [LibraryRow] {
        var groups: [GroupKey: [Track]] = [:]

        for track in sectionTracks {
            let metadata = facts(for: track).metadata
            let key: GroupKey

            if metadata.isEmpty {
                key = GroupKey(isUnsorted: true, artist: "", album: "")
            } else {
                switch grouping {
                case .album:
                    key = GroupKey(
                        isUnsorted: false,
                        artist: (metadata.artist ?? "").lowercased(),
                        album: (metadata.album ?? metadata.title ?? "").lowercased()
                    )
                case .artist:
                    key = GroupKey(
                        isUnsorted: false,
                        artist: (metadata.artist ?? "").lowercased(),
                        album: ""
                    )
                }
            }

            groups[key, default: []].append(track)
        }

        var rows: [LibraryRow] = []

        for (key, tracks) in groups {
            let sortedTracks = tracks.sorted { trackOrder($0) < trackOrder($1) }
            guard let first = sortedTracks.first else { continue }

            let metadata = facts(for: first).metadata
            let isUnsorted = key.isUnsorted

            let title: String
            let subtitle: String?
            let artistName: String

            switch grouping {
            case .album:
                title = isUnsorted
                    ? unsortedFolder
                    : (metadata.album ?? metadata.title ?? "Untitled")
                artistName = isUnsorted
                    ? "Unknown"
                    : (metadata.artist ?? "Unknown Artist")
                subtitle = isUnsorted ? "Files with no metadata" : artistName

            case .artist:
                title = isUnsorted
                    ? unsortedFolder
                    : (metadata.artist ?? "Unknown Artist")
                artistName = title

                let albumCount = Set(sortedTracks.compactMap {
                    facts(for: $0).metadata.album
                }).count

                var parts: [String] = []
                if albumCount > 0 {
                    parts.append(denPodCountText(albumCount, singular: "album"))
                }
                parts.append(denPodCountText(sortedTracks.count, singular: "track"))
                subtitle = isUnsorted ? "Files with no metadata" : parts.joined(separator: " · ")
            }

            let selection: LibrarySelection
            switch grouping {
            case .album:
                selection = .album(title: title, artist: artistName, tracks: sortedTracks)
            case .artist:
                selection = .artist(name: title, tracks: sortedTracks)
            }

            let formatLine: String? = grouping == .album
                ? albumFormatLine(for: sortedTracks)
                : nil

            rows.append(
                LibraryRow(
                    id: "\(grouping)-\(key.isUnsorted)-\(key.artist)\u{1F}\(key.album)",
                    selection: selection,
                    title: title,
                    subtitle: subtitle,
                    formatLine: formatLine,
                    isUnsorted: isUnsorted,
                    sortOrder: DenPodCompanion.SortOrder(metadata: metadata),
                    coverTrack: first,
                    trackCount: sortedTracks.count
                )
            )
        }

        return rows.sorted(by: rowOrder)
    }

    private var trackRows: [LibraryRow] {
        sectionTracks.map { track in
            let trackFacts = facts(for: track)
            let metadata = trackFacts.metadata
            let isUnsorted = metadata.isEmpty
            let title = metadata.title ?? denPodDisplayFilename(track)

            let subtitle: String?
            if isUnsorted {
                subtitle = unsortedFolder
            } else if let artist = metadata.artist, let album = metadata.album {
                subtitle = "\(artist) — \(album)"
            } else if let artist = metadata.artist {
                subtitle = artist
            } else if let album = metadata.album {
                subtitle = album
            } else {
                subtitle = nil
            }

            return LibraryRow(
                id: DenPodLibraryRowIdentity.trackID(for: track),
                selection: .track(track),
                title: title,
                subtitle: subtitle,
                formatLine: store.showFormatAndBitrate
                    ? denPodFormatLine(for: track, bitrateKbps: trackFacts.bitrateKbps)
                    : nil,
                isUnsorted: isUnsorted,
                sortOrder: DenPodCompanion.SortOrder(metadata: metadata),
                coverTrack: track,
                trackCount: 1
            )
        }
        .sorted(by: rowOrder)
    }

    private func rowOrder(_ lhs: LibraryRow, _ rhs: LibraryRow) -> Bool {
        // §7.5's place is the tail, before any alphabetical comparison.
        if lhs.isUnsorted != rhs.isUnsorted { return !lhs.isUnsorted }
        if lhs.sortOrder != rhs.sortOrder { return lhs.sortOrder < rhs.sortOrder }
        let comparison = lhs.title.localizedCaseInsensitiveCompare(rhs.title)
        if comparison != .orderedSame { return comparison == .orderedAscending }
        return lhs.id < rhs.id
    }

    private func trackOrder(_ track: Track) -> String {
        let metadata = facts(for: track).metadata
        let album = (metadata.album ?? "").lowercased()
        let title = (metadata.title ?? denPodDisplayFilename(track)).lowercased()
        let path = SyncPlanner.foldedDevicePath(track.path)
        return "\(album)\u{1F}\(title)\u{1F}\(path)"
    }

    private func facts(for track: Track) -> TrackFacts {
        loadedFacts[track.contentHash] ?? .empty
    }

    private func albumFormatLine(for tracks: [Track]) -> String? {
        denPodAlbumFormatLine(
            for: tracks,
            facts: loadedFacts,
            showFormat: store.showFormatAndBitrate
        )
    }

    // MARK: Actions

    private func isSelected(_ row: LibraryRow) -> Bool {
        DenPodLibraryRowIdentity.isSelected(
            rowID: row.id,
            rowTracks: row.selection.tracks,
            selectedRowID: selectedRowID,
            storeSelectedTrackID: store.selectedTrackID,
            selectedTrackPath: selectedTrackPath)
    }

    private func open(_ row: LibraryRow) {
        selectedRowID = row.id
        selectedTrackPath = row.selection.primaryTrack?.path
        selection = row.selection
        store.selectedTrackID = row.selection.primaryTrack?.contentHash.hex
        isInspectorPresented = true
    }

    private func remove(_ row: LibraryRow) {
        importError = nil
        operationNotice = nil
        // The row's own selection carries the exact `Track` it was drawn from;
        // for a track row that is the exact device path, not just its hash.
        store.removeFromLibrary(row.selection.tracks)

        if selectedRowID == row.id {
            selectedRowID = nil
            selectedTrackPath = nil
            selection = nil
            isInspectorPresented = false
        }
    }

    private func removeSelection(_ selection: LibrarySelection) {
        importError = nil
        operationNotice = nil
        store.removeFromLibrary(selection.tracks)

        selectedRowID = nil
        selectedTrackPath = nil
        self.selection = nil
        isInspectorPresented = false
    }

    @ViewBuilder
    private var inspectorContent: some View {
        if let selection {
            EditorialDetailView(selection: selection, onRemove: {
                removeSelection(selection)
            })
            .id(selection)
            .environment(store)
        } else {
            Text("Select an item to read its notes.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(DenPodTheme.canvas)
        }
    }

    // MARK: Reading the library

    @MainActor
    private func loadFacts() async {
        let tracks = sectionTracks
        let missing = tracks.filter { loadedFacts[$0.contentHash] == nil }

        // Load cached/sidecar timed lyrics for tracks that do not have them
        // yet — bounded, on this background task, reading only what is
        // already on disk (§7.4).
        await loadLyricLines(for: tracks)

        guard !missing.isEmpty else {
            isLoadingFacts = false
            rebuildSearchHaystacks()
            return
        }

        isLoadingFacts = true
        defer {
            if !Task.isCancelled { isLoadingFacts = false }
        }

        let root = store.monitor.connectedDevice?.mountURL
        let loaded = await LibraryMedia.allFacts(for: missing, deviceRoot: root)

        if Task.isCancelled { return }
        loadedFacts.merge(loaded) { _, new in new }
        rebuildSearchHaystacks()
    }

    /// Load timed lyric lines for tracks that do not have them cached yet.
    /// Reads only what is already on disk — a sidecar `.lrc` beside the
    /// audio file or the file's own embedded timed lyrics — so a lyric
    /// phrase can find its song without any network fetch (§7.4).
    private func loadLyricLines(for tracks: [Track]) async {
        var loaded: [String: [LyricsLine]] = [:]
        for track in tracks {
            if Task.isCancelled { break }
            let trackID = DenPodLibraryRowIdentity.trackID(for: track)
            if lyricLinesByTrackID[trackID] != nil { continue }
            let lines = store.loadLyricsLines(for: track)
            if !lines.isEmpty {
                loaded[trackID] = lines
            }
        }
        if Task.isCancelled { return }
        if !loaded.isEmpty {
            lyricLinesByTrackID.merge(loaded) { _, new in new }
        }
    }

    /// Fold each section track's searchable fields once (§3.9's scale: the
    /// fold is paid when facts arrive, not per keystroke). A track whose
    /// facts have not loaded yet contributes its display filename — the
    /// same fallback its row title uses — so it stays findable meanwhile.
    /// Timed lyrics already on disk join the haystack so a lyric phrase
    /// finds its song.
    private func rebuildSearchHaystacks() {
        var rebuilt: [String: String] = [:]
        rebuilt.reserveCapacity(sectionTracks.count)
        for track in sectionTracks {
            let metadata = facts(for: track).metadata
            let trackID = DenPodLibraryRowIdentity.trackID(for: track)
            let lyrics = lyricLinesByTrackID[trackID].map {
                LibrarySearch.lyricSearchText(from: $0)
            }
            rebuilt[trackID] =
                LibrarySearch.haystack(
                    title: metadata.title ?? denPodDisplayFilename(track),
                    artist: metadata.artist,
                    album: metadata.album,
                    filename: denPodDisplayFilename(track),
                    lyrics: lyrics)
        }
        searchHaystacks = rebuilt
    }

    // MARK: Importing

    private var supportsAudioImport: Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks:
            return true
        case .playlists, .games, .settings, .updatesAndRepair, .history, .discover:
            return false
        }
    }

    private var importKind: LibraryKind {
        DenPodLibraryPresentation.importKind(for: section)
    }

    private static let audioContentTypes: [UTType] = {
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
}
