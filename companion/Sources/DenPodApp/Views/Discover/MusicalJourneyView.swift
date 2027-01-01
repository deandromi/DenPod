// DenPod companion — Musical Journey.
//
// Pick a start and an end recording, choose a length, and let
// `MusicalJourney.build` walk through Sonic DNA space between them. The plan is
// a bridge, not a sorted playlist: each step is chosen for acoustic closeness
// to the line between the two endpoints.

import Foundation
import SwiftUI
import DenPodCompanion

public struct MusicalJourneyView: View {
    @Environment(CompanionStore.self) private var store

    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]
    @State private var profiles: [ContentHash: SonicDNA] = [:]
    @State private var startHash: ContentHash?
    @State private var endHash: ContentHash?
    @State private var targetMinutes: Int = 45
    @State private var plan: JourneyPlan?
    @State private var planTrackByHash: [UInt64: Track] = [:]
    @State private var isAnalysing = false
    @State private var isLoading = true
    @State private var statusMessage: String?
    /// DJ4: bumped on every library load; a stale analysis discards its
    /// results instead of replacing newer profiles.
    @State private var libraryGeneration = 0
    @State private var analysisTask: Task<Void, Never>?

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro

                if store.libraryTracks.isEmpty {
                    emptyState
                } else {
                    controls
                    if let plan {
                        planSection(plan)
                    } else {
                        awaitingPlanState
                    }
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task(id: "\(store.libraryTracks.count)-\(store.sonicDNAGeneration)") {
            await loadLibrary()
        }
        .onDisappear { analysisTask?.cancel() }
    }

    // MARK: - Sections

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Musical Journey")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Bridge two recordings through Sonic DNA. The start and end stay fixed; the tracks between them are chosen for an even, close transition.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 20)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    private var controls: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack(alignment: .top, spacing: 24) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Start track")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)

                    Picker("Start track", selection: $startHash) {
                        Text("Choose a start track")
                            .tag(Optional<ContentHash>.none)
                        ForEach(orderedTracks, id: \.track.contentHash) { info in
                            Text(trackLabel(info))
                                .tag(Optional(info.track.contentHash))
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 340, alignment: .leading)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("End track")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)

                    Picker("End track", selection: $endHash) {
                        Text("Choose an end track")
                            .tag(Optional<ContentHash>.none)
                        ForEach(orderedTracks, id: \.track.contentHash) { info in
                            Text(trackLabel(info))
                                .tag(Optional(info.track.contentHash))
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 340, alignment: .leading)
                }
            }

            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text("Target length")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Spacer(minLength: 12)
                    Text("\(targetMinutes) min")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                }
                .frame(maxWidth: 420)

                HStack(spacing: 12) {
                    Slider(
                        value: Binding(
                            get: { Double(targetMinutes) },
                            set: {
                                targetMinutes = min(120, max(20, Int($0.rounded())))
                                invalidatePlan()
                            }
                        ),
                        in: 20...120,
                        step: 5
                    )
                    .frame(maxWidth: 320)
                    .accessibilityLabel("Target length in minutes")

                    Stepper("Target length", value: $targetMinutes, in: 20...120, step: 5)
                        .labelsHidden()
                        .accessibilityLabel("Target length in minutes")
                        .onChange(of: targetMinutes) { _, _ in
                            invalidatePlan()
                        }
                }
            }

            HStack(spacing: 10) {
                Button {
                    buildJourney()
                } label: {
                    Text("Build Journey")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(startHash == nil || endHash == nil || isAnalysing || isLoading)

                Button {
                    analyseLibrary()
                } label: {
                    HStack(spacing: 6) {
                        if isAnalysing {
                            ProgressView().controlSize(.small)
                        }
                        Text(isAnalysing ? "Analysing…" : "Analyse Sonic DNA")
                            .font(DenPodTheme.infoFont)
                    }
                }
                .buttonStyle(.glass)
                .disabled(isAnalysing || isLoading)
            }

            Text(profileSummary)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let statusMessage {
                Text(statusMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
        .onChange(of: startHash) { _, _ in invalidatePlan() }
        .onChange(of: endHash) { _, _ in invalidatePlan() }
    }

    private var awaitingPlanState: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("No journey yet")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Choose two fingerprinted tracks and a length, then build the bridge.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 22)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var emptyState: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Your library is empty")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Add music to your library first. Journeys use the library's own tracks and their local Sonic DNA fingerprints.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 28)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var profileSummary: String {
        let total = store.libraryTracks.count
        let ready = profiles.count
        if isLoading { return "Reading your library…" }
        return "\(ready) of \(total) tracks have a cached Sonic DNA profile. Journeys include fingerprinted tracks only."
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let title = info.displayTitle
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return artist.isEmpty ? title : "\(title) — \(artist)"
    }

    // MARK: - Plan

    @ViewBuilder
    private func planSection(_ plan: JourneyPlan) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("\(DiscoverFormat.countText(plan.tracks.count, singular: "track")) · \(DiscoverFormat.clock(milliseconds: plan.totalDurationMS))")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Text("Target \(DiscoverFormat.clock(milliseconds: plan.targetDurationMS)) · average smoothness \(smoothnessPercent(plan.averageSmoothness))%")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                Spacer(minLength: 16)

                Button {
                    savePlaylist(plan)
                } label: {
                    Text("Save as Playlist")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(playlistTracks(plan).isEmpty || isLoading)
            }

            ForEach(Array(plan.tracks.enumerated()), id: \.offset) { index, candidate in
                trackRow(index: index, candidate: candidate)

                if index < plan.stepDistances.count {
                    transitionRow(index: index, distance: plan.stepDistances[index])
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func trackRow(index: Int, candidate: JourneyCandidate) -> some View {
        let title = candidate.title.trimmingCharacters(in: .whitespacesAndNewlines)
        let artist = candidate.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text("\(index + 1)")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 24, alignment: .trailing)

            VStack(alignment: .leading, spacing: 2) {
                Text(title.isEmpty ? "Untitled track" : title)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)

                Text(artist.isEmpty ? "Unknown artist" : artist)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }

            Spacer(minLength: 16)

            Text(DiscoverFormat.clock(milliseconds: UInt64(candidate.durationMS)))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.vertical, 4)
    }

    private func transitionRow(index: Int, distance: Double) -> some View {
        HStack(spacing: 8) {
            Image(systemName: "arrow.down")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)

            Text("Transition \(index + 1) → \(index + 2) · distance \(String(format: "%.2f", distance)) · \(smoothnessPercent(1.0 / (1.0 + distance)))% closeness")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.leading, 36)
        .padding(.vertical, 2)
    }

    private func smoothnessPercent(_ value: Double) -> Int {
        let clamped = min(1.0, max(0.0, value))
        return Int((clamped * 100).rounded())
    }

    // MARK: - Actions

    @MainActor
    private func loadLibrary() async {
        isLoading = true
        libraryGeneration += 1
        analysisTask?.cancel()
        let tracks = store.libraryTracks
        let root = store.monitor.connectedDevice?.mountURL
        let loaded = await DiscoverLibrary.loadInfos(for: tracks, deviceRoot: root)
        guard !Task.isCancelled else { return }
        infos = loaded

        let loadedProfiles = await DiscoverLibrary.cachedProfiles(for: tracks, store: store)
        guard !Task.isCancelled else { return }
        profiles = loadedProfiles

        if let startHash, !tracks.contains(where: { $0.contentHash == startHash }) {
            self.startHash = nil
            invalidatePlan()
        }
        if let endHash, !tracks.contains(where: { $0.contentHash == endHash }) {
            self.endHash = nil
            invalidatePlan()
        }
        isLoading = false
    }

    private func analyseLibrary() {
        guard !isAnalysing, !isLoading else { return }
        isAnalysing = true
        statusMessage = nil
        let tracks = store.libraryTracks
        let generation = libraryGeneration
        // DJ4: a stored, generation-checked task — results captured from an
        // older library are discarded instead of replacing newer profiles.
        analysisTask = Task { @MainActor in
            defer { isAnalysing = false }
            let results = await store.analyseSonicDNA(for: tracks)
            let loadedProfiles = await DiscoverLibrary.cachedProfiles(for: tracks, store: store)
            guard !Task.isCancelled, generation == libraryGeneration else { return }
            profiles = loadedProfiles
            statusMessage = "Analysed \(results.count) of \(tracks.count) tracks."
        }
    }

    private func invalidatePlan() {
        plan = nil
        planTrackByHash = [:]
    }

    private func buildJourney() {
        guard !isLoading else {
            statusMessage = "Reading your library — try again in a moment."
            return
        }
        guard let startHash, let endHash,
              let startInfo = infos[startHash], let endInfo = infos[endHash] else {
            statusMessage = "Choose a start track and an end track."
            return
        }
        guard let startDNA = profiles[startHash], let endDNA = profiles[endHash] else {
            statusMessage = "Analyse Sonic DNA first so the start and end tracks have fingerprints."
            return
        }

        var candidates: [JourneyCandidate] = []
        var trackByHash: [UInt64: Track] = [:]
        for track in store.libraryTracks {
            guard let info = infos[track.contentHash],
                  let dna = profiles[track.contentHash] else { continue }
            candidates.append(JourneyCandidate(
                hash: dna.hash,
                title: info.displayTitle,
                artist: info.artist,
                path: track.path,
                durationMS: info.durationMS,
                dna: dna
            ))
            trackByHash[dna.hash] = track
        }

        guard let start = candidates.first(where: { $0.hash == startDNA.hash }),
              let end = candidates.first(where: { $0.hash == endDNA.hash }) else {
            statusMessage = "The chosen tracks need cached Sonic DNA profiles."
            return
        }

        let built = MusicalJourney.build(
            from: start,
            to: end,
            targetMinutes: targetMinutes,
            pool: candidates
        )
        plan = built
        planTrackByHash = trackByHash

        if startInfo.track.contentHash == endInfo.track.contentHash {
            statusMessage = "Start and end are the same track; the journey is just that recording."
        } else {
            statusMessage = "Built \(DiscoverFormat.countText(built.tracks.count, singular: "track")) in \(DiscoverFormat.clock(milliseconds: built.totalDurationMS))."
        }
    }

    private func playlistTracks(_ plan: JourneyPlan) -> [Track] {
        plan.tracks.compactMap { planTrackByHash[$0.hash] }
    }

    private func savePlaylist(_ plan: JourneyPlan) {
        guard !isLoading else {
            statusMessage = "Reading your library — try again in a moment."
            return
        }
        guard let startHash, let endHash,
              let startInfo = infos[startHash], let endInfo = infos[endHash] else { return }
        let tracks = playlistTracks(plan)
        guard !tracks.isEmpty else {
            statusMessage = "No tracks to save."
            return
        }
        let startTitle = startInfo.displayTitle
        let endTitle = endInfo.displayTitle
        let name = DiscoverFormat.safeName(
            "Journey — \(startTitle) to \(endTitle)",
            fallback: "Musical Journey"
        )
        let alreadyExists = store.playlists.contains {
            $0.name.caseInsensitiveCompare(name) == .orderedSame
        }
        store.createSimilarPlaylist(name: name, tracks: tracks)
        if alreadyExists {
            statusMessage = "A playlist named \"\(name)\" already exists."
        } else if store.playlists.contains(where: { $0.name == name }) {
            statusMessage = "Saved \"\(name)\" with \(tracks.count) tracks."
        } else {
            statusMessage = "Could not save the playlist."
        }
    }
}
