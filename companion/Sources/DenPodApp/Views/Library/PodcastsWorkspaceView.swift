// DenPod companion — the podcasts workspace.
//
// Podcast feeds are flat sections on the museum wall: feed header, episodes,
// one bottom hairline. No rounded cards and no per-row dividers. The episode
// search is the same flat `DenPodSearchField` as the library and history.

import SwiftUI
import AppKit
import UniformTypeIdentifiers
import DenPodCompanion

struct PodcastsWorkspaceView: View {
    @Environment(CompanionStore.self) private var store
    let sectionTracks: [Track]
    let displayedRows: [LibraryRow]
    let isLoadingFacts: Bool
    let isSearching: Bool
    let searchQuery: String
    let isSelected: (LibraryRow) -> Bool
    let onOpen: (LibraryRow) -> Void
    let onRemove: (LibraryRow) -> Void
    let onImportFiles: () -> Void
    let onImportFolder: () -> Void
    @Binding var importError: String?
    @Binding var operationNotice: String?

    @State private var feedURLInput = ""
    @State private var isFetchingFeed = false
    @State private var episodeSearchText = ""
    @State private var isDownloadingAllEpisodes = false
    @FocusState private var isEpisodeSearchFocused: Bool

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                podcastsBar

                if sectionTracks.isEmpty && store.podcastFeeds.isEmpty {
                    LibraryEmptyState(
                        section: .podcasts,
                        supportsAudioImport: true,
                        onImportFiles: onImportFiles,
                        onImportFolder: onImportFolder
                    )
                    .frame(maxWidth: .infinity, minHeight: 320)
                } else if isLoadingFacts && !sectionTracks.isEmpty {
                    LibraryLoadingState()
                        .frame(minHeight: 120)
                } else if !sectionTracks.isEmpty {
                    VStack(alignment: .leading, spacing: 8) {
                        Text("Library Podcasts")
                            .font(DenPodTheme.headingFont)
                            .foregroundStyle(DenPodTheme.ink)

                        if isSearching && displayedRows.isEmpty {
                            LibraryNoResultsState(section: .podcasts, query: searchQuery)
                        } else {
                            ForEach(displayedRows) { row in
                                LibraryRowView(
                                    row: row,
                                    density: .compact,
                                    accent: store.accent.color,
                                    showFormat: store.showFormatAndBitrate,
                                    isSelected: isSelected(row),
                                    onOpen: { onOpen(row) },
                                    onRemove: { onRemove(row) }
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
                DenPodInlineField("Podcast RSS feed URL (https://…)",
                                  text: $feedURLInput)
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
                DenPodSearchField("Search episodes",
                                  text: $episodeSearchText,
                                  focus: $isEpisodeSearchFocused)
                    .frame(maxWidth: 420, alignment: .leading)

                VStack(alignment: .leading, spacing: 0) {
                    ForEach(store.podcastFeeds) { feed in
                        podcastFeedSection(feed)
                    }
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

    private func podcastFeedSection(_ feed: PodcastFeed) -> some View {
        let episodes = filteredEpisodes(in: feed)
        let query = episodeSearchText.trimmingCharacters(in: .whitespacesAndNewlines)

        return VStack(alignment: .leading, spacing: 8) {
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
                VStack(alignment: .leading, spacing: 2) {
                    ForEach(episodes) { episode in
                        podcastEpisodeRow(episode)
                    }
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
        .padding(.vertical, 12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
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
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    if let date = episode.publishedDateText, !date.isEmpty {
                        Text(date)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                    if isDownloaded {
                        Label("Downloaded", systemImage: "checkmark.circle.fill")
                            .font(DenPodTheme.metaFont)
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
}
