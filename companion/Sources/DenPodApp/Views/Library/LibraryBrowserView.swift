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
// This file is the coordinator only: the catalog, presentation, rows, model,
// header, states, list, playlists and podcasts live in focused files beside it.

import SwiftUI
import AppKit
import UniformTypeIdentifiers
import DenPodCompanion

public struct LibraryBrowserView: View {
    public let section: SidebarSection

    @Environment(CompanionStore.self) private var store

    @State private var model = LibraryBrowserModel()
    @State private var loadedFacts: [ContentHash: TrackFacts] = [:]
    @State private var isLoadingFacts = false
    @State private var lyricLinesByTrackID: [String: [LyricsLine]] = [:]
    @State private var selectedRowID: String?
    @State private var selectedTrackPath: String?
    @State private var selection: LibrarySelection?
    @State private var isInspectorPresented = false
    @State private var isImporterPresented = false
    @State private var importError: String?
    @State private var operationNotice: String?
    @State private var isDropTargeted = false
    @State private var settledQuery = ""
    @State private var sortOption: LibrarySortOption = .artist
    @State private var filterOption: LibraryFilterOption = .all
    @FocusState private var isSearchFocused: Bool
    @State private var lastHandledFocusRequest = 0

    public init(section: SidebarSection) {
        self.section = section
    }

    public var body: some View {
        let tracks = sectionTracks
        let _ = model.update(LibraryBrowserModel.makeRequest(
            section: section,
            tracks: tracks,
            loadedFacts: loadedFacts,
            settledQuery: settledQuery,
            sort: sortOption,
            filter: filterOption,
            lyricLinesByTrackID: lyricLinesByTrackID,
            store: store
        ))
        let displayedRows = model.displayedRows
        let isSearching = model.isSearching
        let subtitle = DenPodLibraryPresentation.headerSubtitle(
            for: section,
            displayedRowCount: displayedRows.count,
            isLoadingFacts: isLoadingFacts,
            podcastFeedCount: store.podcastFeeds.count,
            playlistCount: store.playlists.count
        )

        VStack(alignment: .leading, spacing: 0) {
            LibraryBrowserHeader(
                section: section,
                subtitle: subtitle,
                supportsSearch: supportsSearch && !tracks.isEmpty,
                searchPlaceholder: searchPlaceholder,
                supportsAudioImport: supportsAudioImport,
                supportsArtworkTools: DenPodLibraryPresentation.supportsArtworkTools(for: section),
                lyricsTargetTracks: lyricsTargetTracks(for: tracks),
                searchFocus: $isSearchFocused,
                sort: $sortOption,
                filter: $filterOption,
                onImportFiles: { isImporterPresented = true },
                onImportFolder: { presentAddFolderPanel() },
                onRecentFolder: { path in importRecentFolder(path) },
                onNotice: { operationNotice = $0 }
            )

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
                LibraryPendingRemovalBanner(
                    count: store.pendingDeviceRemovalPaths.count,
                    onCancel: {
                        store.cancelPendingDeviceRemovals()
                        operationNotice = "Pending device removals cancelled."
                    }
                )
                .transition(.opacity)
            }

            if section == .playlists {
                PlaylistsWorkspaceView(importError: $importError,
                                       operationNotice: $operationNotice)
            } else if section == .podcasts {
                PodcastsWorkspaceView(
                    sectionTracks: tracks,
                    displayedRows: displayedRows,
                    isLoadingFacts: isLoadingFacts,
                    isSearching: isSearching,
                    searchQuery: settledQuery,
                    isSelected: { isSelected($0) },
                    onOpen: { open($0) },
                    onRemove: { remove($0) },
                    onImportFiles: { isImporterPresented = true },
                    onImportFolder: { presentAddFolderPanel() },
                    importError: $importError,
                    operationNotice: $operationNotice
                )
            } else if tracks.isEmpty {
                LibraryEmptyState(
                    section: section,
                    supportsAudioImport: supportsAudioImport,
                    onImportFiles: { isImporterPresented = true },
                    onImportFolder: { presentAddFolderPanel() }
                )
            } else if isLoadingFacts {
                LibraryLoadingState()
            } else if isSearching && displayedRows.isEmpty {
                LibraryNoResultsState(section: section, query: settledQuery)
            } else if !tracks.isEmpty {
                LibraryListView(
                    rows: displayedRows,
                    density: store.density,
                    showFormat: store.showFormatAndBitrate,
                    accent: store.accent.color,
                    isSelected: { isSelected($0) },
                    lyricSnippet: { model.lyricSnippet(for: $0) },
                    onOpen: { open($0) },
                    onRemove: { remove($0) }
                )
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
        .onDrop(of: [.fileURL], isTargeted: $isDropTargeted) { providers in
            handleDrop(providers)
        }
        .overlay {
            if isDropTargeted {
                LibraryDropOverlay()
                    .transition(.opacity.combined(with: .scale(scale: 0.985)))
            }
        }
        .denPodChange(on: isDropTargeted)
        .denPodChange(on: store.pendingDeviceRemovalPaths.isEmpty)
        .task(id: tracks) {
            await loadFacts(for: tracks)
        }
        .task(id: store.searchState.query) {
            let query = store.searchState.query
            try? await Task.sleep(nanoseconds: 200_000_000)
            guard !Task.isCancelled else { return }
            settledQuery = query.trimmingCharacters(in: .whitespacesAndNewlines)
        }
        .onChange(of: store.searchState.focusRequestCount) { _, newValue in
            guard newValue != lastHandledFocusRequest else { return }
            lastHandledFocusRequest = newValue
            if supportsSearch && !sectionTracks.isEmpty {
                isSearchFocused = true
            }
        }
        .onAppear {
            settledQuery = store.searchState.query
                .trimmingCharacters(in: .whitespacesAndNewlines)
            if store.searchState.focusRequestCount != lastHandledFocusRequest {
                lastHandledFocusRequest = store.searchState.focusRequestCount
                if supportsSearch && !sectionTracks.isEmpty {
                    Task { @MainActor in isSearchFocused = true }
                }
            }
        }
        .fileImporter(
            isPresented: $isImporterPresented,
            allowedContentTypes: DenPodLibraryPresentation.audioContentTypes,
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
            isDropTargeted = false
        }
    }

    // MARK: - Derived state

    private var sectionTracks: [Track] {
        DenPodLibraryPresentation.sectionTracks(
            from: store.libraryTracks,
            for: section
        )
    }

    private var headerNotice: String? {
        operationNotice ?? store.artworkStatusMessage
    }

    private var supportsSearch: Bool {
        DenPodLibraryPresentation.supportsSearch(for: section)
    }

    private var supportsAudioImport: Bool {
        DenPodLibraryPresentation.supportsAudioImport(for: section)
    }

    private var importKind: LibraryKind {
        DenPodLibraryPresentation.importKind(for: section)
    }

    private var searchPlaceholder: String {
        DenPodLibraryPresentation.searchPlaceholder(for: section)
    }

    private func lyricsTargetTracks(for tracks: [Track]) -> [Track] {
        if let selection {
            return selection.tracks.filter { store.isStaged($0) }
        }
        return tracks.filter { store.isStaged($0) }
    }

    // MARK: - Actions

    private func handleDrop(_ providers: [NSItemProvider]) -> Bool {
        DenPodDropHandler.importDropped(
            providers: providers,
            kind: importKind,
            into: store
        ) { message in
            importError = message
        }
    }

    private func importRecentFolder(_ path: String) {
        DenPodLibraryImportActions.importPath(
            path, kind: importKind, into: store
        ) {
            importError = nil
            operationNotice = nil
        }
    }

    private func presentAddFolderPanel() {
        DenPodLibraryImportActions.presentAddFolderPanel(
            kind: importKind, into: store
        ) {
            importError = nil
            operationNotice = nil
        }
    }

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

    // MARK: - Reading the library

    @MainActor
    private func loadFacts(for tracks: [Track]) async {
        // Prune facts and lyric lines for hashes that no longer exist — after
        // a tag edit re-keys a staged track's content hash (H4/H5), the old
        // hash's cached entries are stale and must not linger.
        let currentHashes = Set(tracks.map(\.contentHash))
        if loadedFacts.keys.contains(where: { !currentHashes.contains($0) }) {
            loadedFacts = loadedFacts.filter { currentHashes.contains($0.key) }
        }

        let missing = tracks.filter { loadedFacts[$0.contentHash] == nil }
        await loadLyricLines(for: tracks)

        guard !missing.isEmpty else {
            isLoadingFacts = false
            return
        }

        isLoadingFacts = true
        defer {
            if !Task.isCancelled { isLoadingFacts = false }
        }

        let root = store.monitor.connectedDevice?.mountURL
        let loaded = await LibraryMedia.allFacts(
            for: missing,
            deviceRoot: root,
            sourceURLs: store.stagedSourceURLs
        )

        if Task.isCancelled { return }
        loadedFacts.merge(loaded) { _, new in new }
    }

    /// Load timed lyric lines for tracks that do not have them cached yet.
    /// Reads only what is already on disk (§7.4).
    ///
    /// M13: uses `loadLyricsLinesAsync(for:)` — the synchronous
    /// `loadLyricsLines(for:)` touches the disk on the main actor. Lookups
    /// run in chunks of at most 6 concurrent detached tasks, so a large
    /// library never spawns unbounded I/O.
    private func loadLyricLines(for tracks: [Track]) async {
        let missing = tracks.filter { track in
            let trackID = DenPodLibraryRowIdentity.trackID(for: track)
            return lyricLinesByTrackID[trackID] == nil
        }
        guard !missing.isEmpty else { return }

        var loaded: [String: [LyricsLine]] = [:]
        let limit = 6
        var start = 0

        while start < missing.count {
            if Task.isCancelled { break }
            let end = min(start + limit, missing.count)
            let chunk = Array(missing[start..<end])

            // Up to `limit` concurrent lookups. Each `loadLyricsLinesAsync`
            // suspends here while its own detached task does the file I/O,
            // so the main actor stays responsive (M13).
            var tasks: [Task<(String, [LyricsLine]), Never>] = []
            for track in chunk {
                let trackID = DenPodLibraryRowIdentity.trackID(for: track)
                tasks.append(Task { @MainActor in
                    let lines = await store.loadLyricsLinesAsync(for: track)
                    return (trackID, lines)
                })
            }
            for task in tasks {
                if Task.isCancelled { break }
                let (trackID, lines) = await task.value
                if !lines.isEmpty {
                    loaded[trackID] = lines
                }
            }

            start = end
        }

        if Task.isCancelled { return }
        if !loaded.isEmpty {
            lyricLinesByTrackID.merge(loaded) { _, new in new }
        }
    }

}
