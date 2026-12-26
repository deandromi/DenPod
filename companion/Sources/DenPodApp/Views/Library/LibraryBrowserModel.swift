// DenPod companion — the memoized library browser.
//
// SwiftUI evaluates a body for reasons that have nothing to do with the
// library: a hover, a focus change, a selection. Grouping, sorting, folding
// search haystacks and matching lyric snippets are all real work at 200k
// tracks (§3.9), so they live here behind one cached request. The model is a
// plain reference object (not observed state) whose `update` returns the
// cached answer when the inputs have not changed.

import Foundation
import DenPodCompanion

enum LibrarySortOption: String, CaseIterable, Identifiable, Sendable {
    case title
    case artist
    case album
    case fileSize

    var id: String { rawValue }

    var displayName: String {
        switch self {
        case .title: return "Title"
        case .artist: return "Artist"
        case .album: return "Album"
        case .fileSize: return "File Size"
        }
    }
}

enum LibraryFilterOption: String, CaseIterable, Identifiable, Sendable {
    case all
    case onDevice
    case staged
    case pending
    case unsorted
    case missingCover

    var id: String { rawValue }

    var displayName: String {
        switch self {
        case .all: return "All"
        case .onDevice: return "On Device"
        case .staged: return "Staged"
        case .pending: return "Pending"
        case .unsorted: return "Unsorted"
        case .missingCover: return "Missing Cover"
        }
    }
}

final class LibraryBrowserModel {
    struct Request: Equatable {
        let section: SidebarSection
        let tracks: [Track]
        let facts: [ContentHash: TrackFacts]
        let showFormat: Bool
        let query: String
        let sort: LibrarySortOption
        let filter: LibraryFilterOption
        let stagedHashes: Set<ContentHash>
        let stagedPaths: Set<String>
        let deviceHashes: Set<ContentHash>
        let devicePaths: Set<String>
        let pendingHashes: Set<ContentHash>
        let pendingPaths: Set<String>
        let missingCoverHashes: Set<ContentHash>
        let lyricLinesByTrackID: [String: [LyricsLine]]

        init(section: SidebarSection = .tracks,
             tracks: [Track],
             facts: [ContentHash: TrackFacts] = [:],
             showFormat: Bool = true,
             query: String = "",
             sort: LibrarySortOption = .artist,
             filter: LibraryFilterOption = .all,
             stagedHashes: Set<ContentHash> = [],
             stagedPaths: Set<String> = [],
             deviceHashes: Set<ContentHash> = [],
             devicePaths: Set<String> = [],
             pendingHashes: Set<ContentHash> = [],
             pendingPaths: Set<String> = [],
             missingCoverHashes: Set<ContentHash> = [],
             lyricLinesByTrackID: [String: [LyricsLine]] = [:]) {
            self.section = section
            self.tracks = tracks
            self.facts = facts
            self.showFormat = showFormat
            self.query = query
            self.sort = sort
            self.filter = filter
            self.stagedHashes = stagedHashes
            self.stagedPaths = stagedPaths
            self.deviceHashes = deviceHashes
            self.devicePaths = devicePaths
            self.pendingHashes = pendingHashes
            self.pendingPaths = pendingPaths
            self.missingCoverHashes = missingCoverHashes
            self.lyricLinesByTrackID = lyricLinesByTrackID
        }
    }

    private struct HaystackSource: Equatable {
        let tracks: [Track]
        let facts: [ContentHash: TrackFacts]
        let lyricLinesByTrackID: [String: [LyricsLine]]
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

    private var lastRequest: Request?
    private var haystackSource: HaystackSource?
    private var lyricSnippets: [String: String] = [:]

    /// All rows for the section, sorted for the active sort option.
    private(set) var rows: [LibraryRow] = []
    /// Rows after the active filter and settled search query.
    private(set) var displayedRows: [LibraryRow] = []
    /// Folded per-track haystacks, rebuilt when facts or lyric lines change.
    private(set) var searchHaystacks: [String: String] = [:]
    private(set) var isSearching = false

    /// Test/instrumentation hook: how many times the derived rows were rebuilt.
    private(set) var recomputeCountForTesting = 0

    /// Recompute only when the request changed. Returns true when it rebuilt.
    @discardableResult
    func update(_ request: Request) -> Bool {
        if let lastRequest, lastRequest == request { return false }
        lastRequest = request
        recomputeCountForTesting += 1

        let source = HaystackSource(
            tracks: request.tracks,
            facts: request.facts,
            lyricLinesByTrackID: request.lyricLinesByTrackID
        )
        if haystackSource != source {
            haystackSource = source
            searchHaystacks = Self.buildSearchHaystacks(for: request)
        }

        let baseRows: [LibraryRow]
        switch request.section {
        case .albums, .podcasts, .audiobooks:
            baseRows = Self.groupedRows(for: request, by: .album)
        case .artists:
            baseRows = Self.groupedRows(for: request, by: .artist)
        case .tracks, .games:
            baseRows = Self.trackRows(for: request)
        case .playlists, .settings, .updatesAndRepair, .history, .discover:
            baseRows = []
        }

        let sorted = baseRows.sorted { Self.rowOrder($0, $1, sort: request.sort) }
        rows = sorted

        let filtered = sorted.filter { Self.passesFilter($0, request: request) }
        isSearching = !LibrarySearch.tokens(request.query).isEmpty

        let matched: [LibraryRow]
        if isSearching {
            matched = filtered.filter {
                Self.matchesSearch($0, query: request.query,
                                   haystacks: searchHaystacks)
            }
        } else {
            matched = filtered
        }
        displayedRows = matched

        var snippets: [String: String] = [:]
        if isSearching {
            for row in matched {
                if let snippet = Self.lyricSnippet(
                    for: row,
                    query: request.query,
                    linesByTrackID: request.lyricLinesByTrackID
                ) {
                    snippets[row.id] = snippet
                }
            }
        }
        lyricSnippets = snippets
        return true
    }

    func lyricSnippet(for row: LibraryRow) -> String? {
        lyricSnippets[row.id]
    }

    /// Build the request from the store's current staging/device/pending views.
    @MainActor
    static func makeRequest(
        section: SidebarSection,
        tracks: [Track],
        loadedFacts: [ContentHash: TrackFacts],
        settledQuery: String,
        sort: LibrarySortOption,
        filter: LibraryFilterOption,
        lyricLinesByTrackID: [String: [LyricsLine]],
        store: CompanionStore
    ) -> Request {
        let staged = store.stagedTracks
        let deviceEntries = store.deviceSnapshot.entries
        let planItems = store.currentPlan?.items ?? []
        let pendingRemovals = store.pendingDeviceRemovalPaths
        let missingCover = Set(tracks.filter { track in
            let fact = loadedFacts[track.contentHash] ?? .empty
            return !fact.metadata.hasEmbeddedCover
                && store.fetchedCovers[track.contentHash] == nil
        }.map(\.contentHash))

        return Request(
            section: section,
            tracks: tracks,
            facts: loadedFacts,
            showFormat: store.showFormatAndBitrate,
            query: settledQuery,
            sort: sort,
            filter: filter,
            stagedHashes: Set(staged.map(\.contentHash)),
            stagedPaths: Set(staged.map { SyncPlanner.foldedDevicePath($0.path) }),
            deviceHashes: Set(deviceEntries.map(\.sourceHash)),
            devicePaths: Set(deviceEntries.map {
                SyncPlanner.foldedDevicePath($0.path)
            }),
            pendingHashes: Set(planItems.map(\.sourceHash)),
            pendingPaths: Set(planItems.map {
                SyncPlanner.foldedDevicePath($0.path)
            }).union(pendingRemovals.map { SyncPlanner.foldedDevicePath($0) }),
            missingCoverHashes: missingCover,
            lyricLinesByTrackID: lyricLinesByTrackID
        )
    }

    // MARK: - Row construction

    private static func facts(for track: Track,
                              request: Request) -> TrackFacts {
        request.facts[track.contentHash] ?? .empty
    }

    private static func groupedRows(for request: Request,
                                    by grouping: Grouping) -> [LibraryRow] {
        var groups: [GroupKey: [Track]] = [:]

        for track in request.tracks {
            let metadata = facts(for: track, request: request).metadata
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
            let sortedTracks = tracks.sorted {
                trackOrder($0, request: request) < trackOrder($1, request: request)
            }
            guard let first = sortedTracks.first else { continue }

            let metadata = facts(for: first, request: request).metadata
            let isUnsorted = key.isUnsorted
            let title: String
            let subtitle: String?
            let artistName: String
            let albumName: String

            switch grouping {
            case .album:
                title = isUnsorted
                    ? unsortedFolder
                    : (metadata.album ?? metadata.title ?? "Untitled")
                artistName = isUnsorted ? "Unknown" : (metadata.artist ?? "Unknown Artist")
                albumName = isUnsorted ? "" : title
                subtitle = isUnsorted ? "Files with no metadata" : artistName
            case .artist:
                title = isUnsorted
                    ? unsortedFolder
                    : (metadata.artist ?? "Unknown Artist")
                artistName = title
                albumName = ""
                let albumCount = Set(sortedTracks.compactMap {
                    facts(for: $0, request: request).metadata.album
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
                ? denPodAlbumFormatLine(for: sortedTracks,
                                        facts: request.facts,
                                        showFormat: request.showFormat)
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
                    trackCount: sortedTracks.count,
                    totalBytes: sortedTracks.reduce(UInt64(0)) { $0 &+ $1.bytes },
                    artistSortKey: artistName,
                    albumSortKey: albumName
                )
            )
        }
        return rows
    }

    private static func trackRows(for request: Request) -> [LibraryRow] {
        request.tracks.map { track in
            let trackFacts = facts(for: track, request: request)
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
                formatLine: request.showFormat
                    ? denPodFormatLine(for: track, bitrateKbps: trackFacts.bitrateKbps)
                    : nil,
                isUnsorted: isUnsorted,
                sortOrder: DenPodCompanion.SortOrder(metadata: metadata),
                coverTrack: track,
                trackCount: 1,
                totalBytes: track.bytes,
                artistSortKey: metadata.artist ?? "",
                albumSortKey: metadata.album ?? ""
            )
        }
    }

    private static func trackOrder(_ track: Track, request: Request) -> String {
        let metadata = facts(for: track, request: request).metadata
        let album = (metadata.album ?? "").lowercased()
        let title = (metadata.title ?? denPodDisplayFilename(track)).lowercased()
        let path = SyncPlanner.foldedDevicePath(track.path)
        return "\(album)\u{1F}\(title)\u{1F}\(path)"
    }

    // MARK: - Sort, filter, search

    static func rowOrder(_ lhs: LibraryRow, _ rhs: LibraryRow,
                         sort: LibrarySortOption) -> Bool {
        // §7.5's place is the tail, before any alphabetical comparison.
        if lhs.isUnsorted != rhs.isUnsorted { return !lhs.isUnsorted }

        let primary: ComparisonResult
        switch sort {
        case .title:
            primary = lhs.title.localizedCaseInsensitiveCompare(rhs.title)
        case .artist:
            primary = lhs.artistSortKey.localizedCaseInsensitiveCompare(rhs.artistSortKey)
        case .album:
            primary = lhs.albumSortKey.localizedCaseInsensitiveCompare(rhs.albumSortKey)
        case .fileSize:
            if lhs.totalBytes != rhs.totalBytes {
                return lhs.totalBytes > rhs.totalBytes
            }
            primary = .orderedSame
        }

        if primary != .orderedSame { return primary == .orderedAscending }
        if lhs.sortOrder != rhs.sortOrder { return lhs.sortOrder < rhs.sortOrder }
        let titleComparison = lhs.title.localizedCaseInsensitiveCompare(rhs.title)
        if titleComparison != .orderedSame {
            return titleComparison == .orderedAscending
        }
        return lhs.id < rhs.id
    }

    private static func passesFilter(_ row: LibraryRow,
                                     request: Request) -> Bool {
        switch request.filter {
        case .all:
            return true
        case .unsorted:
            return row.isUnsorted
        case .staged:
            return row.selection.tracks.contains { track in
                request.stagedHashes.contains(track.contentHash)
                    || request.stagedPaths.contains(SyncPlanner.foldedDevicePath(track.path))
            }
        case .onDevice:
            return row.selection.tracks.contains { track in
                request.deviceHashes.contains(track.contentHash)
                    || request.devicePaths.contains(SyncPlanner.foldedDevicePath(track.path))
            }
        case .pending:
            return row.selection.tracks.contains { track in
                request.pendingHashes.contains(track.contentHash)
                    || request.pendingPaths.contains(SyncPlanner.foldedDevicePath(track.path))
            }
        case .missingCover:
            return row.selection.tracks.contains { track in
                request.missingCoverHashes.contains(track.contentHash)
            }
        }
    }

    private static func matchesSearch(_ row: LibraryRow, query: String,
                                      haystacks: [String: String]) -> Bool {
        let rowText = LibrarySearch.haystack(
            title: row.title,
            artist: row.subtitle,
            album: nil,
            filename: nil
        )
        if LibrarySearch.matches(query: query, haystack: rowText) { return true }
        return row.selection.tracks.contains { track in
            LibrarySearch.matches(
                query: query,
                haystack: haystacks[DenPodLibraryRowIdentity.trackID(for: track)] ?? ""
            )
        }
    }

    // MARK: - Haystacks and lyric snippets

    private static func buildSearchHaystacks(for request: Request) -> [String: String] {
        var rebuilt: [String: String] = [:]
        rebuilt.reserveCapacity(request.tracks.count)
        for track in request.tracks {
            let metadata = facts(for: track, request: request).metadata
            let trackID = DenPodLibraryRowIdentity.trackID(for: track)
            let lyrics = request.lyricLinesByTrackID[trackID].map {
                LibrarySearch.lyricSearchText(from: $0)
            }
            rebuilt[trackID] = LibrarySearch.haystack(
                title: metadata.title ?? denPodDisplayFilename(track),
                artist: metadata.artist,
                album: metadata.album,
                filename: denPodDisplayFilename(track),
                lyrics: lyrics
            )
        }
        return rebuilt
    }

    private static func lyricSnippet(
        for row: LibraryRow,
        query: String,
        linesByTrackID: [String: [LyricsLine]]
    ) -> String? {
        for track in row.selection.tracks {
            let trackID = DenPodLibraryRowIdentity.trackID(for: track)
            guard let lines = linesByTrackID[trackID], !lines.isEmpty else { continue }
            if let match = LibrarySearch.matchingLyricLine(query: query, in: lines) {
                let stamp = DenPodLyrics.formatTimestamp(match.timeMilliseconds)
                return "♪ \(stamp) · \"\(match.text)\""
            }
        }
        return nil
    }
}
