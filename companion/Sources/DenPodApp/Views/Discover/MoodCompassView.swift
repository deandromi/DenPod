// DenPod companion — Mood Compass.
//
// A two-axis acoustic compass: Up is Energetic, Down is Calm, Left is
// Melancholy and Right is Upbeat. Tracks are mapped only from their Sonic DNA
// fingerprints (`MoodCompass.map`), never from titles, genres or history.

import Foundation
import SwiftUI
import DenPodCompanion

private struct MoodDirection: Identifiable {
    let label: String
    let angleDegrees: Double
    let radius: Double

    var id: String { label }

    var coordinate: MoodCoordinate {
        MoodCoordinate.from(angleDegrees: angleDegrees, radius: radius)
    }
}

private struct MoodCompassDial: View {
    let coordinate: MoodCoordinate
    let accent: Color
    let onSelect: (MoodCoordinate) -> Void

    private let size: CGFloat = 300

    private var dialRadius: CGFloat { size / 2 - 62 }

    var body: some View {
        ZStack {
            Canvas { context, canvasSize in
                let center = CGPoint(x: canvasSize.width / 2, y: canvasSize.height / 2)
                let radius = min(canvasSize.width, canvasSize.height) / 2 - 62

                let outer = CGRect(
                    x: center.x - radius,
                    y: center.y - radius,
                    width: radius * 2,
                    height: radius * 2
                )
                context.stroke(Path(ellipseIn: outer),
                               with: .color(DenPodTheme.hairline),
                               lineWidth: 1)

                let inner = outer.insetBy(dx: radius / 2, dy: radius / 2)
                context.stroke(Path(ellipseIn: inner),
                               with: .color(DenPodTheme.hairline.opacity(0.55)),
                               style: StrokeStyle(lineWidth: 1, dash: [3, 4]))

                var axes = Path()
                axes.move(to: CGPoint(x: center.x - radius, y: center.y))
                axes.addLine(to: CGPoint(x: center.x + radius, y: center.y))
                axes.move(to: CGPoint(x: center.x, y: center.y - radius))
                axes.addLine(to: CGPoint(x: center.x, y: center.y + radius))
                context.stroke(axes, with: .color(DenPodTheme.hairline), lineWidth: 1)

                let dotX = center.x + CGFloat(coordinate.valence) / 100 * radius
                let dotY = center.y - CGFloat(coordinate.arousal) / 100 * radius
                let dotSide: CGFloat = 14
                let dotRect = CGRect(
                    x: dotX - dotSide / 2,
                    y: dotY - dotSide / 2,
                    width: dotSide,
                    height: dotSide
                )
                context.fill(Path(ellipseIn: dotRect), with: .color(accent))
                context.stroke(Path(ellipseIn: dotRect.insetBy(dx: -4, dy: -4)),
                               with: .color(accent.opacity(0.35)),
                               lineWidth: 1)
            }

            Text("Energetic")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .position(x: size / 2, y: 12)
            Text("Calm")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .position(x: size / 2, y: size - 12)
            Text("Melancholy")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .position(x: 32, y: size / 2)
            Text("Upbeat")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .position(x: size - 28, y: size / 2)
        }
        .frame(width: size, height: size)
        .contentShape(Circle())
        .gesture(
            DragGesture(minimumDistance: 0)
                .onChanged { value in
                    handle(location: value.location)
                }
        )
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Mood compass")
        .accessibilityValue("\(coordinate.quadrantLabel), valence \(coordinate.valence), arousal \(coordinate.arousal)")
        .accessibilityHint("Click or drag to choose a mood direction")
    }

    private func handle(location: CGPoint) {
        let center = CGPoint(x: size / 2, y: size / 2)
        let dx = location.x - center.x
        let dy = location.y - center.y
        let distance = sqrt(dx * dx + dy * dy)
        guard distance > 0.5 else {
            onSelect(MoodCoordinate(valence: 0, arousal: 0))
            return
        }
        let radius = min(1.0, Double(distance / dialRadius))
        var degrees = atan2(Double(dx), Double(-dy)) * 180.0 / .pi
        if degrees < 0 { degrees += 360.0 }
        onSelect(MoodCoordinate.from(angleDegrees: degrees, radius: radius))
    }
}

public struct MoodCompassView: View {
    @Environment(CompanionStore.self) private var store

    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]
    @State private var profiles: [ContentHash: SonicDNA] = [:]
    @State private var mappedEntries: [MoodEntry] = []
    @State private var trackByHash: [UInt64: Track] = [:]
    @State private var infoByHash: [UInt64: DiscoverTrackInfo] = [:]
    @State private var target = MoodCoordinate.from(angleDegrees: 45, radius: 0.8)
    @State private var isAnalysing = false
    @State private var isLoading = true
    @State private var statusMessage: String?
    /// DJ4: bumped on every library load; a stale analysis discards its
    /// results instead of replacing newer profiles.
    @State private var libraryGeneration = 0
    @State private var analysisTask: Task<Void, Never>?

    private static let directions: [MoodDirection] = [
        MoodDirection(label: "Energetic", angleDegrees: 0, radius: 0.9),
        MoodDirection(label: "Energetic & Upbeat", angleDegrees: 45, radius: 0.9),
        MoodDirection(label: "Upbeat", angleDegrees: 90, radius: 0.9),
        MoodDirection(label: "Calm & Upbeat", angleDegrees: 135, radius: 0.9),
        MoodDirection(label: "Calm", angleDegrees: 180, radius: 0.9),
        MoodDirection(label: "Calm & Melancholy", angleDegrees: 225, radius: 0.9),
        MoodDirection(label: "Melancholy", angleDegrees: 270, radius: 0.9),
        MoodDirection(label: "Energetic & Melancholy", angleDegrees: 315, radius: 0.9),
    ]

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro

                if store.libraryTracks.isEmpty {
                    emptyState
                } else {
                    compassSection
                    matchesSection
                    syncSection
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
            Text("Mood Compass")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Up is Energetic, down is Calm, left is Melancholy and right is Upbeat. Click or drag the compass, or pick a direction, to find the closest fingerprinted tracks.")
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

    private var compassSection: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack(alignment: .top, spacing: 24) {
                MoodCompassDial(
                    coordinate: target,
                    accent: store.accent.color,
                    onSelect: { target = $0 }
                )

                VStack(alignment: .leading, spacing: 12) {
                    VStack(alignment: .leading, spacing: 3) {
                        Text(target.quadrantLabel)
                            .font(DenPodTheme.nameFont)
                            .foregroundStyle(DenPodTheme.ink)

                        Text("Valence \(target.valence) · Arousal \(target.arousal)")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }

                    HStack(spacing: 10) {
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

                    Text("Quick directions")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)

                    LazyVGrid(
                        columns: [GridItem(.adaptive(minimum: 170), spacing: 8, alignment: .leading)],
                        alignment: .leading,
                        spacing: 6
                    ) {
                        ForEach(Self.directions) { direction in
                            Button {
                                target = direction.coordinate
                            } label: {
                                HStack(spacing: 8) {
                                    Text(direction.label)
                                        .font(DenPodTheme.infoFont)
                                        .lineLimit(1)
                                    Spacer(minLength: 4)
                                    Text("\(Int(direction.angleDegrees))°")
                                        .font(DenPodTheme.metaFont)
                                        .foregroundStyle(DenPodTheme.muted)
                                }
                                .padding(.horizontal, 8)
                                .padding(.vertical, 5)
                            }
                            .buttonStyle(.plain)
                            .denPodSelectionMark(
                                isSelected: target == direction.coordinate,
                                accent: store.accent.color
                            )
                        }
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }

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
    }

    private var matches: [MoodEntry] {
        MoodCompass.nearest(to: target, in: mappedEntries, limit: 20)
    }

    private var matchedTracks: [Track] {
        var seen = Set<UInt64>()
        return matches.compactMap { entry in
            guard seen.insert(entry.hash).inserted else { return nil }
            return trackByHash[entry.hash]
        }
    }

    private var matchesSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline, spacing: 16) {
                Text("Closest Tracks")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Spacer(minLength: 16)

                Button {
                    savePlaylist()
                } label: {
                    Text("Save as Playlist")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(matchedTracks.isEmpty || isLoading)
            }

            if mappedEntries.isEmpty {
                Text("No tracks are mapped yet. Analyse Sonic DNA to give the compass something to match.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else if matches.isEmpty {
                Text("No fingerprinted tracks could be matched.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(Array(matches.enumerated()), id: \.element.hash) { rank, entry in
                    if let info = infoByHash[entry.hash] {
                        matchRow(rank: rank, entry: entry, info: info)
                    }
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func matchRow(rank: Int, entry: MoodEntry, info: DiscoverTrackInfo) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text("\(rank + 1)")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 24, alignment: .trailing)

            VStack(alignment: .leading, spacing: 2) {
                Text(info.displayTitle)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)

                Text("\(info.displayArtist) · \(entry.coordinate.quadrantLabel)")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }

            Spacer(minLength: 16)

            Text("distance \(distanceText(for: entry))")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.vertical, 4)
    }

    private func distanceText(for entry: MoodEntry) -> String {
        let dv = Double(Int(entry.coordinate.valence) - Int(target.valence))
        let da = Double(Int(entry.coordinate.arousal) - Int(target.arousal))
        return String(format: "%.0f", sqrt(dv * dv + da * da))
    }

    private var syncSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Mood Table")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Write the mapped coordinates to .denpod/mood-compass.bin so the device can read them.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let device = store.monitor.connectedDevice {
                HStack(spacing: 10) {
                    Button {
                        syncMoodTable()
                    } label: {
                        Text("Sync Mood Table")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                    .disabled(mappedEntries.isEmpty || isLoading)

                    Text("\(device.name) is mounted.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            } else {
                Text("Connect and mount a DenPod to sync the mood table.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var emptyState: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Your library is empty")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Add music to your library, then analyse Sonic DNA so the compass can place its tracks.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 28)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var profileSummary: String {
        if isLoading { return "Reading your library…" }
        let total = store.libraryTracks.count
        return "\(mappedEntries.count) of \(total) tracks are mapped on the compass."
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
        rebuildMappings()
        isLoading = false
    }

    private func rebuildMappings() {
        var entries: [MoodEntry] = []
        var tracks: [UInt64: Track] = [:]
        var trackInfos: [UInt64: DiscoverTrackInfo] = [:]
        var seen = Set<UInt64>()
        for track in store.libraryTracks {
            guard let dna = profiles[track.contentHash] else { continue }
            guard seen.insert(dna.hash).inserted else { continue }
            entries.append(MoodEntry(hash: dna.hash, coordinate: MoodCompass.map(dna)))
            tracks[dna.hash] = track
            if let info = infos[track.contentHash] {
                trackInfos[dna.hash] = info
            }
        }
        mappedEntries = entries
        trackByHash = tracks
        infoByHash = trackInfos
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
            rebuildMappings()
            statusMessage = "Analysed \(results.count) of \(tracks.count) tracks."
        }
    }

    private func savePlaylist() {
        guard !isLoading else {
            statusMessage = "Reading your library — try again in a moment."
            return
        }
        let tracks = matchedTracks
        guard !tracks.isEmpty else {
            statusMessage = "No tracks to save."
            return
        }
        let name = DiscoverFormat.safeName(
            "Mood — \(target.quadrantLabel)",
            fallback: "Mood Compass"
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

    private func syncMoodTable() {
        guard !isLoading else {
            statusMessage = "Reading your library — try again in a moment."
            return
        }
        guard let device = store.monitor.connectedDevice else {
            statusMessage = "Connect and mount a DenPod first."
            return
        }
        let mount = device.mountURL
        do {
            let table = MoodCompassTable(entries: mappedEntries)
            try table.write(to: mount)
            statusMessage = "Mood table synced to \(device.name)."
        } catch {
            statusMessage = "Could not sync the mood table: \(error.localizedDescription)"
        }
    }
}
