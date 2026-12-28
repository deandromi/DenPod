// DenPod companion — Intelligent Transitions.
//
// Order a few library tracks or load a playlist, then plan the joins. Each
// adjacent pair gets a transition style, a plain-English reason, exact timing
// and a small overlap timeline. Planning is always a person's button press
// (§7.4).

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

struct IntelligentTransitionsView: View {
    private enum SequenceSource: String, CaseIterable, Identifiable {
        case library
        case playlist

        var id: String { rawValue }

        var title: String {
            switch self {
            case .library: return "Library"
            case .playlist: return "Playlist"
            }
        }
    }

    private struct AdjacentPair: Identifiable {
        let first: DiscoverTrackInfo
        let second: DiscoverTrackInfo

        var id: ContentHash { first.track.contentHash }
    }

    @Environment(CompanionStore.self) private var store

    let infos: [ContentHash: DiscoverTrackInfo]
    let profiles: [ContentHash: SonicDNA]
    let isLoadingLibrary: Bool
    /// False while the Mastering Vault room covers this one; audio stops.
    let isActive: Bool

    @State private var source: SequenceSource = .library
    @State private var sequence: [ContentHash] = []
    @State private var selectedTrackHash: ContentHash?
    @State private var quickPairStartHash: ContentHash?
    @State private var selectedPlaylistID: String?
    @State private var statusMessage: String?

    @State private var plannedTransitions: [AudioCraftPlannedTransition] = []
    @State private var isPlanning = false
    @State private var planMessage: String?

    @State private var audioPlayer = DiscoverAudioPlayer()
    @State private var previewingTransitionID: Int?

    /// DJ2: planning consumes `infos`/`profiles`, so it waits for readiness.
    private var readiness: DiscoverLibraryReadiness {
        DiscoverLibraryReadiness(isLoading: isLoadingLibrary,
                                 trackCount: store.libraryTracks.count)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                DiscoverIntro(
                    title: "Intelligent Transitions",
                    subtitle: "Choose an ordered sequence from your library or a playlist, then plan the joins. Each pair gets a style, a plain-English reason and an exact overlap or trim in seconds."
                )

                if store.libraryTracks.isEmpty {
                    DiscoverBlock(spacing: 0) {
                        DiscoverEmptyState(
                            title: "Your library is empty",
                            message: "Add music to your library first. Transitions are planned from reachable local edge audio, cached Sonic DNA and the tracks’ own metadata."
                        )
                    }
                } else {
                    sequenceSection
                    planSection
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task {
            ensureSelections()
        }
        .onChange(of: store.libraryTracks) { _, _ in
            ensureSelections()
        }
        .onChange(of: store.playlists) { _, _ in
            ensureSelections()
        }
        .onDisappear { audioPlayer.stop() }
        .onChange(of: isActive) { _, active in
            if !active { audioPlayer.stop() }
        }
    }

    // MARK: - Derived state

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    private var adjacentPairs: [AdjacentPair] {
        let tracks = orderedTracks
        guard tracks.count >= 2 else { return [] }
        return (0..<(tracks.count - 1)).map {
            AdjacentPair(first: tracks[$0], second: tracks[$0 + 1])
        }
    }

    private var trackByContentHash: [ContentHash: Track] {
        var map: [ContentHash: Track] = [:]
        for track in store.libraryTracks {
            map[track.contentHash] = track
        }
        return map
    }

    // MARK: - Sections

    private var sequenceSection: some View {
        DiscoverBlock(spacing: 14) {
            DiscoverBlockHeader(title: "Ordered Sequence")

            Picker("Sequence source", selection: $source) {
                ForEach(SequenceSource.allCases) { item in
                    Text(item.title).tag(item)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .frame(maxWidth: 260, alignment: .leading)
            .accessibilityLabel("Sequence source")

            if source == .library {
                librarySequenceControls
            } else {
                playlistControls
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Text("Tracks in order")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Spacer(minLength: 12)
                DiscoverMetaText(DiscoverFormat.countText(sequence.count, singular: "track"))
                if !sequence.isEmpty {
                    DiscoverActionButton(title: "Clear", small: true, action: clearSequence)
                }
            }

            if sequence.isEmpty {
                DiscoverEmptyState(
                    title: "No tracks yet",
                    message: "Use an adjacent pair, add a track, or load a playlist."
                )
            } else {
                ForEach(Array(sequence.enumerated()), id: \.offset) { index, hash in
                    sequenceRow(hash: hash, index: index)
                }
            }

            DiscoverStatusNote(message: statusMessage)
        }
    }

    @ViewBuilder
    private var librarySequenceControls: some View {
        if adjacentPairs.isEmpty {
            DiscoverStatusNote(message: "Add at least two tracks to the library to use an adjacent pair.")
        } else {
            DiscoverField("Two adjacent library tracks") {
                Picker("Adjacent pair", selection: Binding(
                    get: { quickPairStartHash },
                    set: { newValue in
                        quickPairStartHash = newValue
                        useAdjacentPair(startingAt: newValue)
                    }
                )) {
                    Text("Choose an adjacent pair")
                        .tag(Optional<ContentHash>.none)
                    ForEach(adjacentPairs) { pair in
                        Text("\(pair.first.pickerLabel()) → \(pair.second.pickerLabel())")
                            .tag(Optional(pair.first.track.contentHash))
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(maxWidth: 480, alignment: .leading)
                .accessibilityLabel("Adjacent pair")
            }
        }

        HStack(alignment: .bottom, spacing: 10) {
            DiscoverTrackPicker(
                label: "Add a library track",
                selection: $selectedTrackHash,
                tracks: orderedTracks,
                maxWidth: 400,
                filterable: true
            )
            DiscoverActionButton(title: "Add to Sequence",
                                 systemImage: "plus",
                                 action: addSelectedTrack)
                .disabled(selectedTrackHash == nil)
        }
    }

    @ViewBuilder
    private var playlistControls: some View {
        if store.playlists.isEmpty {
            DiscoverStatusNote(message: "No playlists in your library yet. Create one in the Playlist section or use a library sequence.")
        } else {
            DiscoverField("Playlist") {
                Picker("Playlist", selection: Binding(
                    get: { selectedPlaylistID },
                    set: { newValue in
                        selectedPlaylistID = newValue
                        loadPlaylist(id: newValue)
                    }
                )) {
                    Text("Choose a playlist")
                        .tag(Optional<String>.none)
                    ForEach(store.playlists) { playlist in
                        Text("\(playlist.name) (\(DiscoverFormat.countText(playlist.trackPaths.count, singular: "track")))")
                            .tag(Optional(playlist.id))
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(maxWidth: 420, alignment: .leading)
                .accessibilityLabel("Playlist")
            }
        }
    }

    @ViewBuilder
    private func sequenceRow(hash: ContentHash, index: Int) -> some View {
        if let info = info(for: hash) {
            let title = info.displayTitle
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text("\(index + 1)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
                    .frame(width: 22, alignment: .trailing)

                VStack(alignment: .leading, spacing: 2) {
                    Text(title)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineLimit(1)
                    Text(info.displayArtist)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }

                Spacer(minLength: 12)

                Text(info.durationMS > 0 ? info.durationLabel : "—")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()

                DiscoverActionButton(title: "Up", small: true) {
                    moveSequenceTrack(from: index, by: -1)
                }
                .disabled(index == 0)
                .accessibilityLabel("Move \(title) up")

                DiscoverActionButton(title: "Down", small: true) {
                    moveSequenceTrack(from: index, by: 1)
                }
                .disabled(index == sequence.count - 1)
                .accessibilityLabel("Move \(title) down")

                DiscoverActionButton(title: "Remove", small: true) {
                    removeSequenceTrack(at: index)
                }
                .accessibilityLabel("Remove \(title) from sequence")
            }
            .padding(.vertical, 3)
        }
    }

    private var planSection: some View {
        DiscoverBlock(spacing: 14) {
            DiscoverBlockHeader(
                title: "Plan Transitions",
                subtitle: "Planning reads only the first and last eight seconds of reachable local files. Tempo and pulse come from cached Sonic DNA when available."
            ) {
                DiscoverActionButton(
                    title: "Plan Transitions",
                    busyTitle: "Planning…",
                    isBusy: isPlanning,
                    action: planTransitions
                )
                .disabled(sequence.count < 2 || isPlanning || !readiness.isReady)
            }

            DiscoverMetaText(profileSummary)
            if let pendingNote = readiness.pendingNote {
                DiscoverStatusNote(message: pendingNote)
            }
            DiscoverStatusNote(message: planMessage)

            if !plannedTransitions.isEmpty {
                transitionPlanList
            }

            if audioPlayer.isPlaying || audioPlayer.isPaused,
               let title = audioPlayer.nowPlayingTitle {
                HStack(spacing: 8) {
                    DiscoverBadge(text: "Preview", accent: store.accent.color)
                    DiscoverMetaText("Playing join: \(title)")
                    DiscoverActionButton(title: "Stop", small: true,
                                         action: { audioPlayer.stop() })
                }
            }
            DiscoverStatusNote(message: audioPlayer.lastError)
        }
    }

    private var transitionPlanList: some View {
        VStack(alignment: .leading, spacing: 14) {
            DiscoverBlockHeader(title: "Planned Cues") {
                HStack(spacing: 12) {
                    DiscoverMetaText(DiscoverFormat.countText(plannedTransitions.count,
                                                              singular: "transition"))
                    DiscoverActionButton(title: "Export Cues Summary",
                                         action: exportTransitions)
                }
            }

            ForEach(plannedTransitions) { transition in
                TransitionCueRow(transition: transition,
                                 accent: store.accent.color,
                                 isPreviewing: previewingTransitionID == transition.id
                                     && (audioPlayer.isPlaying || audioPlayer.isPaused),
                                 onPreviewJoin: { togglePreviewJoin(transition) })
            }
        }
        .padding(.top, 4)
    }

    private var profileSummary: String {
        let total = store.libraryTracks.count
        let ready = profiles.count
        return "\(ready) of \(total) tracks have cached Sonic DNA. Edge silence and energy are measured only when you press Plan Transitions; BPM and pulse come from cached DNA when present."
    }

    private func info(for hash: ContentHash) -> DiscoverTrackInfo? {
        if let info = infos[hash] { return info }
        if let track = trackByContentHash[hash] {
            return DiscoverTrackInfo(track: track, title: "", artist: "",
                                     album: "", durationMS: 0)
        }
        return nil
    }

    // MARK: - Actions

    private func ensureSelections() {
        let tracks = orderedTracks
        let validHashes = Set(tracks.map { $0.track.contentHash })

        let pruned = sequence.filter { validHashes.contains($0) }
        if pruned != sequence {
            sequence = pruned
            invalidatePlan()
        }

        if let selectedTrackHash, validHashes.contains(selectedTrackHash) {
            // keep
        } else {
            selectedTrackHash = tracks.first?.track.contentHash
        }

        if let quickPairStartHash,
           adjacentPairs.contains(where: { $0.first.track.contentHash == quickPairStartHash }) {
            // keep
        } else {
            quickPairStartHash = adjacentPairs.first?.first.track.contentHash
        }

        if let selectedPlaylistID,
           store.playlists.contains(where: { $0.id == selectedPlaylistID }) {
            // keep
        } else {
            selectedPlaylistID = store.playlists.first?.id
        }
    }

    private func addSelectedTrack() {
        guard let hash = selectedTrackHash, let info = info(for: hash) else {
            statusMessage = "Choose a track first."
            return
        }
        if sequence.contains(hash) {
            statusMessage = "That track is already in the sequence."
            return
        }
        sequence.append(hash)
        invalidatePlan()
        statusMessage = "Added “\(info.displayTitle)” to the sequence."
    }

    private func useAdjacentPair(startingAt hash: ContentHash?) {
        guard let hash,
              let pair = adjacentPairs.first(where: { $0.first.track.contentHash == hash }) else {
            return
        }
        sequence = [pair.first.track.contentHash, pair.second.track.contentHash]
        invalidatePlan()
        statusMessage = "Sequence set to “\(pair.first.displayTitle)” → “\(pair.second.displayTitle)”."
    }

    private func loadPlaylist(id: String?) {
        guard let id,
              let playlist = store.playlists.first(where: { $0.id == id }) else {
            return
        }
        var byPath: [String: Track] = [:]
        for track in store.libraryTracks {
            byPath[track.path] = track
        }
        let matched = playlist.trackPaths.compactMap { path -> ContentHash? in
            if let track = byPath[path] { return track.contentHash }
            if let normalized = try? PlaylistCodec.normalizeTrackPath(path),
               let track = byPath[normalized] {
                return track.contentHash
            }
            return nil
        }
        guard !matched.isEmpty else {
            statusMessage = "No tracks in “\(playlist.name)” are in the current library."
            return
        }
        sequence = matched
        invalidatePlan()
        let missing = playlist.trackPaths.count - matched.count
        var note = "Loaded \(DiscoverFormat.countText(matched.count, singular: "track")) from “\(playlist.name)”."
        if missing > 0 {
            note += " \(missing) playlist path\(missing == 1 ? "" : "s") not found in the library."
        }
        statusMessage = note
    }

    private func moveSequenceTrack(from index: Int, by offset: Int) {
        let destination = index + offset
        guard sequence.indices.contains(index),
              sequence.indices.contains(destination) else { return }
        let item = sequence.remove(at: index)
        sequence.insert(item, at: destination)
        invalidatePlan()
    }

    private func removeSequenceTrack(at index: Int) {
        guard sequence.indices.contains(index) else { return }
        let removed = sequence.remove(at: index)
        invalidatePlan()
        let title = info(for: removed)?.displayTitle ?? "track"
        statusMessage = "Removed “\(title)” from the sequence."
    }

    private func clearSequence() {
        sequence = []
        invalidatePlan()
        statusMessage = "Cleared the sequence."
    }

    private func invalidatePlan() {
        plannedTransitions = []
        planMessage = nil
        previewingTransitionID = nil
        audioPlayer.stop()
    }

    /// Render and play the join for one planned pair: the outgoing tail, the
    /// cue's equal-power bridge, then the incoming head (§7.4: explicit press).
    private func togglePreviewJoin(_ transition: AudioCraftPlannedTransition) {
        if previewingTransitionID == transition.id,
           audioPlayer.isPlaying || audioPlayer.isPaused {
            audioPlayer.stop()
            previewingTransitionID = nil
            return
        }
        guard sequence.indices.contains(transition.id),
              sequence.indices.contains(transition.id + 1),
              let fromTrack = trackByContentHash[sequence[transition.id]],
              let toTrack = trackByContentHash[sequence[transition.id + 1]] else {
            planMessage = "Those tracks are no longer in the library."
            return
        }
        let root = store.monitor.connectedDevice?.mountURL
        guard let fromURL = LibraryMedia.fileURL(for: fromTrack, deviceRoot: root),
              let toURL = LibraryMedia.fileURL(for: toTrack, deviceRoot: root) else {
            planMessage = "Preview needs both tracks’ local audio files — one isn’t reachable on disk."
            return
        }
        previewingTransitionID = transition.id
        planMessage = nil
        audioPlayer.playTransitionPreview(outgoingURL: fromURL,
                                          incomingURL: toURL,
                                          cue: transition.cue,
                                          fromTitle: transition.fromTitle,
                                          toTitle: transition.toTitle)
    }

    private func planTransitions() {
        guard !isPlanning else { return }
        guard readiness.isReady else {
            planMessage = readiness.blockedNote
            return
        }
        let hashes = sequence
        guard hashes.count >= 2 else {
            planMessage = "Choose at least two tracks in order before planning."
            return
        }

        let tracks = trackByContentHash
        var entries: [TransitionPlanEntry] = []
        entries.reserveCapacity(hashes.count)
        for hash in hashes {
            guard let track = tracks[hash] else {
                planMessage = "Some tracks in the sequence are no longer in the library."
                return
            }
            let title = infos[hash]?.displayTitle
                ?? URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
            entries.append(TransitionPlanEntry(hash: hash,
                                               track: track,
                                               title: title))
        }

        isPlanning = true
        planMessage = nil
        plannedTransitions = []

        let root = store.monitor.connectedDevice?.mountURL
        let loadedInfos = infos
        let loadedProfiles = profiles

        Task { @MainActor in
            defer { isPlanning = false }
            let built = await TransitionPlanBuilder.build(
                entries: entries,
                infos: loadedInfos,
                profiles: loadedProfiles,
                deviceRoot: root
            )
            guard !Task.isCancelled else { return }
            plannedTransitions = built.transitions
            planMessage = built.message
        }
    }

    private func exportTransitions() {
        guard !plannedTransitions.isEmpty else { return }
        do {
            let data = try AudioCraftFormat.exportJSONData(for: plannedTransitions)
            let panel = NSSavePanel()
            panel.title = "Export Transition Cues"
            panel.prompt = "Export"
            panel.canCreateDirectories = true
            panel.nameFieldStringValue = "Transition Cues.json"
            panel.allowedContentTypes = [.json]
            guard panel.runModal() == .OK, let url = panel.url else { return }
            try data.write(to: url, options: .atomic)
            planMessage = "Exported \(url.lastPathComponent)."
        } catch {
            planMessage = "Couldn’t export the cue summary: \(error.localizedDescription)"
        }
    }
}
