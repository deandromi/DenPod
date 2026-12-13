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
// §7.4 is the other half: the only way in is the file picker. There is no drop
// target, no second library and no automatic change to the device.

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
    private static var artworkMisses: Set<ContentHash> = []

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
        factsCache[track.contentHash] = loaded
        return loaded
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

            await withTaskGroup(of: (ContentHash, TrackFacts).self) { group in
                for track in chunk {
                    group.addTask {
                        let facts = await loadFacts(
                            for: track,
                            deviceRoot: deviceRoot,
                            sourceURL: sourceURLs[track.contentHash]
                        )
                        return (track.contentHash, facts)
                    }
                }
                for await (hash, facts) in group {
                    factsCache[hash] = facts
                    results[hash] = facts
                }
            }

            start = end
        }

        return results
    }

    /// The file's own cover art, or nil. A lookup is never automatic (§7.5).
    static func artwork(for track: Track, deviceRoot: URL?,
                        sourceURL: URL? = nil) async -> NSImage? {
        if let cached = artworkCache[track.contentHash] { return cached }
        if artworkMisses.contains(track.contentHash) { return nil }

        guard let url = fileURL(for: track, deviceRoot: deviceRoot,
                                sourceURL: sourceURL) else {
            artworkMisses.insert(track.contentHash)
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

        artworkMisses.insert(track.contentHash)
        return nil
    }

    // MARK: Reading the asset

    private static func loadFacts(for track: Track, deviceRoot: URL?,
                                  sourceURL: URL? = nil) async -> TrackFacts {
        guard let url = fileURL(for: track, deviceRoot: deviceRoot,
                                sourceURL: sourceURL) else {
            return .empty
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

        return TrackFacts(
            metadata: TrackMetadata(
                title: title,
                artist: artist,
                album: album,
                hasEmbeddedCover: hasArtwork
            ),
            bitrateKbps: bitrate
        )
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
    @State private var image: NSImage?
    @State private var didFinish = false

    private var fetchedCoverByteCount: Int {
        track.flatMap { store.fetchedCovers[$0.contentHash]?.count } ?? 0
    }

    var body: some View {
        ZStack {
            Rectangle()
                .fill(DenPodTheme.hairline.opacity(0.12))

            if let image {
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
        .task(id: "\(track?.contentHash.hex ?? ""):\(fetchedCoverByteCount)") {
            image = nil
            didFinish = false

            guard let track else {
                didFinish = true
                return
            }

            let root = store.monitor.connectedDevice?.mountURL
            let embedded = await LibraryMedia.artwork(for: track, deviceRoot: root)
            if let embedded {
                image = embedded
            } else if let cached = store.fetchedCovers[track.contentHash] {
                image = NSImage(data: cached)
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
        .buttonStyle(.plain)
        .contextMenu {
            Button("Open Details", action: onOpen)
            Divider()
            Button(removalLabel, role: .destructive, action: onRemove)
        }
    }

    private var removalLabel: String {
        switch row.selection {
        case .album: return "Remove Album from Staging"
        case .artist: return "Remove Artist from Staging"
        case .track: return "Remove from Staging"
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
    @State private var selection: LibrarySelection?
    @State private var isInspectorPresented = false
    @State private var isImporterPresented = false
    @State private var importError: String?
    @State private var newPlaylistName = ""
    @State private var feedURLInput = ""
    @State private var isFetchingFeed = false
    // §7.1: search is a Mac decision tool (§4.6/§4.11 keep it off the device).
    // `searchText` is what is typed; `debouncedSearchText` is what rows are
    // filtered by, 200 ms behind it, so a 200k-track library (§3.9) is not
    // re-filtered per keystroke. `searchHaystacks` holds each track's folded
    // title/artist/album/filename, rebuilt when facts (re)load — filtering
    // itself never auto-syncs anything (§7.4); it only narrows the wall.
    @State private var searchText = ""
    @State private var debouncedSearchText = ""
    @State private var searchHaystacks: [ContentHash: String] = [:]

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

            if section == .playlists {
                playlistsWorkspace
            } else {
                if section == .podcasts {
                    podcastsBar
                }

                if sectionTracks.isEmpty && (section != .podcasts || store.podcastFeeds.isEmpty) {
                    emptyState
                } else if isLoadingFacts {
                    loadingState
                } else if isSearching && displayedRows.isEmpty {
                    noResultsState
                } else if !sectionTracks.isEmpty {
                    list
                }
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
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
                Task { await store.addFiles(urls: urls, kind: importKind) }
            case .failure(let error):
                importError = "Could not add files: \(error.localizedDescription)"
            }
        }
        .inspector(isPresented: $isInspectorPresented) {
            inspectorContent
                .inspectorColumnWidth(min: 320, ideal: 400, max: 520)
        }
        .onChange(of: section) { _, _ in
            selectedRowID = nil
            selection = nil
            isInspectorPresented = false
            importError = nil
            searchText = ""
            debouncedSearchText = ""
        }
    }

    // MARK: Header

    private var header: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .firstTextBaseline, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text(section.title)
                        .font(DenPodTheme.displayFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Text(headerSubtitle)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                Spacer(minLength: 16)

                if supportsAudioImport && !sectionTracks.isEmpty {
                    addFilesButton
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

    private var addFilesButton: some View {
        Button {
            isImporterPresented = true
        } label: {
            Label("Add Audio Files…", systemImage: "plus")
                .font(DenPodTheme.infoFont)
        }
        .buttonStyle(.glass)
        .help("Add audio files to the library")
    }

    /// Search is offered in every section whose rows come from tracks.
    /// Playlists have their own workspace (and no rows to filter here);
    /// Settings and Updates never reach this view.
    private var supportsSearch: Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks, .games:
            return true
        case .playlists, .history, .settings, .updatesAndRepair:
            return false
        }
    }

    private var searchField: some View {
        HStack(spacing: 8) {
            Image(systemName: "magnifyingglass")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)

            TextField("Search \(section.title.lowercased())", text: $searchText)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .accessibilityLabel("Search \(section.title)")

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
        case .settings, .updatesAndRepair, .history: return ""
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
                Button {
                    isImporterPresented = true
                } label: {
                    Label("Add Audio Files…", systemImage: "plus")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .padding(.top, 2)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    // MARK: Playlists & Podcasts

    private var playlistsWorkspace: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                HStack(spacing: 10) {
                    TextField("New playlist name", text: $newPlaylistName)
                        .textFieldStyle(.roundedBorder)
                        .frame(maxWidth: 280)

                    Button("Create Playlist") {
                        let name = newPlaylistName.trimmingCharacters(in: .whitespacesAndNewlines)
                        guard !name.isEmpty else { return }
                        store.addPlaylist(name: name)
                        newPlaylistName = ""
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
                    .disabled(newPlaylistName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                }

                if store.playlists.isEmpty {
                    Text("No playlists yet. Create one above to sync /Playlists/*.m3u on the DenPod.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .padding(.top, 12)
                } else {
                    let availablePaths = Array(
                        Set(store.stagedTracks.map(\.path) + store.deviceSnapshot.entries.map(\.path))
                    ).sorted()

                    ForEach(store.playlists) { playlist in
                        VStack(alignment: .leading, spacing: 10) {
                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(playlist.name)
                                        .font(DenPodTheme.headingFont)
                                        .foregroundStyle(DenPodTheme.ink)
                                    Text(denPodCountText(playlist.trackPaths.count, singular: "track"))
                                        .font(DenPodTheme.metaFont)
                                        .foregroundStyle(DenPodTheme.muted)
                                }

                                Spacer()

                                if !availablePaths.isEmpty {
                                    Menu("Add Track") {
                                        ForEach(availablePaths, id: \.self) { path in
                                            Button(path) {
                                                store.addTrack(path, toPlaylist: playlist.name)
                                            }
                                        }
                                    }
                                    .buttonStyle(.glass)
                                }

                                Button("Delete", role: .destructive) {
                                    store.deletePlaylist(id: playlist.id)
                                }
                                .buttonStyle(.glass)
                            }

                            if playlist.trackPaths.isEmpty {
                                Text("Empty playlist")
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            } else {
                                VStack(alignment: .leading, spacing: 4) {
                                    ForEach(playlist.trackPaths, id: \.self) { path in
                                        Text(path)
                                            .font(DenPodTheme.metaFont)
                                            .foregroundStyle(DenPodTheme.ink)
                                            .lineLimit(1)
                                            .truncationMode(.middle)
                                    }
                                }
                            }
                        }
                        .padding(16)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 14))
                        .overlay {
                            RoundedRectangle(cornerRadius: 14)
                                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
                        }
                    }
                }
            }
            .padding(28)
        }
    }

    private var podcastsBar: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 10) {
                TextField("Podcast RSS feed URL (https://…)", text: $feedURLInput)
                    .textFieldStyle(.roundedBorder)
                    .frame(maxWidth: 360)

                Button(isFetchingFeed ? "Fetching…" : "Add Feed") {
                    let raw = feedURLInput.trimmingCharacters(in: .whitespacesAndNewlines)
                    guard let url = URL(string: raw), !isFetchingFeed else {
                        importError = "Enter a valid podcast RSS URL."
                        return
                    }
                    importError = nil
                    isFetchingFeed = true
                    Task { @MainActor in
                        defer { isFetchingFeed = false }
                        do {
                            let feed = try await PodcastFeedClient().fetchFeed(url: url)
                            if !store.podcastFeeds.contains(where: { $0.feedURL == feed.feedURL }) {
                                store.podcastFeeds.append(feed)
                            }
                            feedURLInput = ""
                        } catch {
                            importError = error.localizedDescription
                        }
                    }
                }
                .buttonStyle(.glass)
                .disabled(feedURLInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || isFetchingFeed)
            }

            if !store.podcastFeeds.isEmpty {
                ForEach(store.podcastFeeds) { feed in
                    VStack(alignment: .leading, spacing: 10) {
                        HStack(alignment: .firstTextBaseline) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(feed.title)
                                    .font(DenPodTheme.nameFont)
                                    .foregroundStyle(DenPodTheme.ink)
                                Text(denPodCountText(feed.episodes.count, singular: "episode"))
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            Spacer()
                        }

                        if !feed.episodes.isEmpty {
                            Divider().background(DenPodTheme.hairline.opacity(0.6))
                            ForEach(Array(feed.episodes.prefix(8))) { episode in
                                let isDownloading = store.downloadingEpisodeIDs.contains(episode.id)
                                HStack(spacing: 12) {
                                    VStack(alignment: .leading, spacing: 2) {
                                        Text(episode.title)
                                            .font(DenPodTheme.infoFont)
                                            .foregroundStyle(DenPodTheme.ink)
                                            .lineLimit(1)
                                        if let duration = episode.durationSeconds {
                                            Text("\(duration / 60)m \(duration % 60)s")
                                                .font(.caption2)
                                                .foregroundStyle(DenPodTheme.muted)
                                        }
                                    }

                                    Spacer()

                                    Button(isDownloading ? "Downloading…" : "Download & Stage") {
                                        Task { @MainActor in
                                            await store.downloadAndStagePodcastEpisode(episode)
                                        }
                                    }
                                    .buttonStyle(.glass)
                                    .disabled(isDownloading)
                                }
                            }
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
            }
        }
        .padding(.horizontal, 28)
        .padding(.top, 14)
    }

    /// The library has tracks but the settled query matches none of them.
    /// Distinct from `emptyState`: nothing is wrong with the library, and
    /// clearing the search brings every row back.
    private var noResultsState: some View {
        VStack(spacing: 6) {
            Text("No matches for \u{201C}\(debouncedSearchText)\u{201D}")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("No track, artist or album in \(section.title.lowercased()) matches. Search covers titles, artists, albums and file names in the staged library.")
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
        case .settings, .updatesAndRepair, .history: return "Nothing here"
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
            return "Add audio files as podcasts and they will be kept together."
        case .audiobooks:
            return "Add audio files as audiobooks and they will be kept together."
        case .playlists:
            return "Playlists are kept on the device. The companion does not make a second library."
        case .games:
            return "Games arrive with a device sync."
        case .settings, .updatesAndRepair, .history:
            return ""
        }
    }

    // MARK: The list

    @ViewBuilder
    private var list: some View {
        switch store.density {
        case .compact, .standard:
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 0) {
                    ForEach(displayedRows) { row in
                        LibraryRowView(
                            row: row,
                            density: store.density,
                            accent: store.accent.color,
                            showFormat: store.showFormatAndBitrate,
                            isSelected: isSelected(row),
                            onOpen: { open(row) },
                            onRemove: { remove(row) }
                        )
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
                        LibraryRowView(
                            row: row,
                            density: store.density,
                            accent: store.accent.color,
                            showFormat: store.showFormatAndBitrate,
                            isSelected: isSelected(row),
                            onOpen: { open(row) },
                            onRemove: { remove(row) }
                        )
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
        let staged = store.stagedTracks

        switch section {
        case .podcasts:
            return staged.filter { $0.kind == .podcasts }
        case .audiobooks:
            return staged.filter { $0.kind == .audiobooks }
        case .games:
            return staged.filter { $0.kind == .games }
        case .playlists:
            // There is no playlist model in this build. The section is honest
            // about it rather than drawing an album list under a false name.
            return []
        case .settings, .updatesAndRepair, .history:
            return []
        default:
            return staged.filter { $0.kind == .music }
        }
    }

    private var rows: [LibraryRow] {
        switch section {
        case .albums, .podcasts, .audiobooks:
            return groupedRows(by: .album)
        case .artists:
            return groupedRows(by: .artist)
        case .tracks, .games:
            return trackRows
        case .playlists, .settings, .updatesAndRepair, .history:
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
                    haystack: searchHaystacks[track.contentHash] ?? "")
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
                id: track.contentHash.hex,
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
        return lhs.title.localizedCaseInsensitiveCompare(rhs.title) == .orderedAscending
    }

    private func trackOrder(_ track: Track) -> String {
        let metadata = facts(for: track).metadata
        let album = (metadata.album ?? "").lowercased()
        let title = (metadata.title ?? denPodDisplayFilename(track)).lowercased()
        return "\(album)\u{1F}\(title)"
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
        if selectedRowID == row.id { return true }
        guard let selectedTrackID = store.selectedTrackID else { return false }
        return row.selection.tracks.contains { $0.contentHash.hex == selectedTrackID }
    }

    private func open(_ row: LibraryRow) {
        selectedRowID = row.id
        selection = row.selection
        store.selectedTrackID = row.selection.primaryTrack?.contentHash.hex
        isInspectorPresented = true
    }

    private func remove(_ row: LibraryRow) {
        for track in row.selection.tracks {
            store.removeStagedTrack(id: track.contentHash)
        }

        if selectedRowID == row.id {
            selectedRowID = nil
            selection = nil
            isInspectorPresented = false
        }
    }

    private func removeSelectionFromStaging(_ selection: LibrarySelection) {
        for track in selection.tracks {
            store.removeStagedTrack(id: track.contentHash)
        }

        selectedRowID = nil
        self.selection = nil
        isInspectorPresented = false
    }

    @ViewBuilder
    private var inspectorContent: some View {
        if let selection {
            EditorialDetailView(selection: selection, onRemove: {
                removeSelectionFromStaging(selection)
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

    /// Fold each section track's searchable fields once (§3.9's scale: the
    /// fold is paid when facts arrive, not per keystroke). A track whose
    /// facts have not loaded yet contributes its display filename — the
    /// same fallback its row title uses — so it stays findable meanwhile.
    private func rebuildSearchHaystacks() {
        var rebuilt: [ContentHash: String] = [:]
        rebuilt.reserveCapacity(sectionTracks.count)
        for track in sectionTracks {
            let metadata = facts(for: track).metadata
            rebuilt[track.contentHash] = LibrarySearch.haystack(
                title: metadata.title ?? denPodDisplayFilename(track),
                artist: metadata.artist,
                album: metadata.album,
                filename: denPodDisplayFilename(track))
        }
        searchHaystacks = rebuilt
    }

    // MARK: Importing

    private var supportsAudioImport: Bool {
        switch section {
        case .albums, .artists, .tracks, .podcasts, .audiobooks:
            return true
        case .playlists, .games, .settings, .updatesAndRepair, .history:
            return false
        }
    }

    private var importKind: LibraryKind {
        switch section {
        case .podcasts: return .podcasts
        case .audiobooks: return .audiobooks
        case .games: return .games
        default: return .music
        }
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
