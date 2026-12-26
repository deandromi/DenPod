// DenPod companion — the library wall's header.
//
// Title, count, quiet actions, the flat Find Everywhere field and the museum
// sort/filter menus. No rounded search box, no chips, no cards: controls read
// as lines and words on the wall.

import SwiftUI
import DenPodCompanion

struct LibraryBrowserHeader: View {
    @Environment(CompanionStore.self) private var store

    let section: SidebarSection
    let subtitle: String
    let supportsSearch: Bool
    let searchPlaceholder: String
    let supportsAudioImport: Bool
    let supportsArtworkTools: Bool
    let lyricsTargetTracks: [Track]
    let searchFocus: FocusState<Bool>.Binding
    @Binding var sort: LibrarySortOption
    @Binding var filter: LibraryFilterOption
    let onImportFiles: () -> Void
    let onImportFolder: () -> Void
    let onRecentFolder: (String) -> Void
    let onNotice: (String?) -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .center, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text(section.title)
                        .font(DenPodTheme.displayFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Text(subtitle)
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

            if supportsSearch {
                searchRow
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - Find Everywhere and museum controls

    private var queryBinding: Binding<String> {
        Binding(
            get: { store.searchState.query },
            set: { store.searchState.query = $0 }
        )
    }

    private var searchRow: some View {
        HStack(alignment: .center, spacing: 20) {
            DenPodSearchField(searchPlaceholder,
                              text: queryBinding,
                              focus: searchFocus)
                .frame(maxWidth: 420, alignment: .leading)

            Spacer(minLength: 12)

            HStack(spacing: 18) {
                sortMenu
                filterMenu
            }
        }
        .padding(.horizontal, 28)
        .padding(.bottom, 12)
    }

    private var sortMenu: some View {
        Menu {
            ForEach(LibrarySortOption.allCases) { option in
                Button {
                    sort = option
                } label: {
                    if sort == option {
                        Label(option.displayName, systemImage: "checkmark")
                    } else {
                        Text(option.displayName)
                    }
                }
            }
        } label: {
            HStack(spacing: 5) {
                Text("Sort")
                    .foregroundStyle(DenPodTheme.muted)
                Text(sort.displayName)
                    .foregroundStyle(DenPodTheme.ink)
            }
            .font(DenPodTheme.metaFont)
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize()
        .accessibilityLabel("Sort library")
        .help("Sort the library")
    }

    private var filterMenu: some View {
        Menu {
            ForEach(LibraryFilterOption.allCases) { option in
                Button {
                    filter = option
                } label: {
                    if filter == option {
                        Label(option.displayName, systemImage: "checkmark")
                    } else {
                        Text(option.displayName)
                    }
                }
            }
        } label: {
            HStack(spacing: 5) {
                Text("Filter")
                    .foregroundStyle(DenPodTheme.muted)
                Text(filter.displayName)
                    .foregroundStyle(DenPodTheme.ink)
            }
            .font(DenPodTheme.metaFont)
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize()
        .accessibilityLabel("Filter library")
        .help("Filter what the library shows")
    }

    // MARK: - Import and metadata actions

    private var addMenu: some View {
        Menu {
            Button(action: onImportFiles) {
                Label("Add Audio Files…", systemImage: "doc.badge.plus")
            }

            Button(action: onImportFolder) {
                Label("Add Folder…", systemImage: "folder.badge.plus")
            }

            if !store.recentFolders.isEmpty {
                Section("Recent Folders") {
                    ForEach(store.recentFolders.prefix(6), id: \.self) { path in
                        Button(URL(fileURLWithPath: path).lastPathComponent.isEmpty
                               ? path
                               : URL(fileURLWithPath: path).lastPathComponent) {
                            onRecentFolder(path)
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
                onNotice(nil)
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
                onNotice(nil)
                let tracks = lyricsTargetTracks
                guard !tracks.isEmpty else { return }
                Task { @MainActor in
                    let count = await store.fetchLyrics(for: tracks)
                    if count > 0 {
                        onNotice("Fetched lyrics for \(count) track\(count == 1 ? "" : "s").")
                    } else {
                        onNotice(store.statusMessage ?? "No lyrics were found.")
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
}
