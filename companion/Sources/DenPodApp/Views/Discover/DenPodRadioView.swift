// DenPod companion — DenPod Radio.
//
// Build an offline radio programme from the library: a spoken show intro,
// ordered music, per-track introductions, artist stories, station jingles and
// an outro. Nothing leaves the Mac.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

struct DenPodRadioView: View {
    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]
    let isLoadingLibrary: Bool
    /// False while another studio tab covers this room; playback stops then.
    let isActive: Bool

    @State private var showTitle = "DenPod Radio"
    @State private var themeDescription = ""
    @State private var targetMinutes = 30
    @State private var includeJingles = true
    @State private var programme: RadioProgramme?
    @State private var isBuilding = false
    @State private var statusMessage: String?

    @State private var audioPlayer = DiscoverAudioPlayer()
    @State private var spokenHost = true

    /// DJ2: building a programme consumes `infos`, so it waits for readiness.
    private var readiness: DiscoverLibraryReadiness {
        DiscoverLibraryReadiness(isLoading: isLoadingLibrary,
                                 trackCount: store.libraryTracks.count)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                DiscoverIntro(
                    title: "DenPod Radio",
                    subtitle: "Build an offline radio programme from your library: a spoken intro, ordered music, track introductions, artist stories, station jingles and an outro. Nothing leaves the Mac."
                )
                controls
                programmeSection
                if programme != nil {
                    playbackSection
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .onDisappear { audioPlayer.stop() }
        .onChange(of: isActive) { _, active in
            if !active { audioPlayer.stop() }
        }
    }

    private var controls: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "Build a Programme")

            DiscoverField("Show title") {
                TextField("Show title", text: $showTitle)
                    .discoverInputField()
                    .frame(maxWidth: 420)
            }

            DiscoverField("Theme") {
                TextField("Late-night soul, Sunday morning folk…",
                          text: $themeDescription)
                    .discoverInputField()
                    .frame(maxWidth: 420)
            }

            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text("Running time")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Spacer(minLength: 12)
                    Text("\(targetMinutes) min")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .monospacedDigit()
                }
                .frame(maxWidth: 420)

                HStack(spacing: 12) {
                    Slider(
                        value: Binding(
                            get: { Double(targetMinutes) },
                            set: { targetMinutes = min(120, max(10, Int($0.rounded()))) }
                        ),
                        in: 10...120,
                        step: 5
                    )
                    .frame(maxWidth: 320)
                    .accessibilityLabel("Running time in minutes")

                    Stepper("Running time", value: $targetMinutes,
                            in: 10...120, step: 5)
                        .labelsHidden()
                        .accessibilityLabel("Running time in minutes")
                }
            }

            Toggle("Include spoken station jingles", isOn: $includeJingles)
                .toggleStyle(.switch)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)

            if store.libraryTracks.isEmpty {
                DiscoverStatusNote(message: "Add music to your library to build a programme.")
            } else if let pendingNote = readiness.pendingNote {
                DiscoverStatusNote(message: pendingNote)
            }

            DiscoverActionFooter(note: statusMessage) {
                DiscoverActionButton(
                    title: "Build Programme",
                    busyTitle: "Building…",
                    systemImage: "radio",
                    isBusy: isBuilding,
                    action: buildProgramme
                )
                .disabled(isBuilding || !readiness.isReady)
            }
        }
    }

    @ViewBuilder
    private var programmeSection: some View {
        if let programme {
            DiscoverBlock(spacing: 12) {
                DiscoverBlockHeader(
                    title: programme.showTitle,
                    subtitle: programmeSummary(programme)
                ) {
                    HStack(spacing: 10) {
                        DiscoverActionButton(title: "Save M3U…",
                                             systemImage: "square.and.arrow.down") {
                            saveM3U(programme)
                        }
                        DiscoverActionButton(title: "Add to Playlists",
                                             systemImage: "plus") {
                            addToPlaylists(programme)
                        }
                    }
                }

                if !programme.themeDescription.isEmpty {
                    Text(programme.themeDescription)
                        .font(DenPodTheme.bodySerifFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }

                VStack(alignment: .leading, spacing: 6) {
                    Text("Transcript")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Text(programme.scriptTranscript())
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineSpacing(3)
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .padding(.top, 4)
            }
        } else {
            DiscoverBlock(spacing: 0) {
                DiscoverEmptyState(
                    title: "No programme yet",
                    message: "Choose a title, theme and running time, then build the programme. Its transcript and playlist appear here."
                )
            }
        }
    }

    private func programmeSummary(_ programme: RadioProgramme) -> String {
        let musicCount = programme.segments.filter { $0.kind == .musicTrack }.count
        let spokenCount = programme.segments.filter { $0.kind != .musicTrack }.count
        return "\(DiscoverFormat.clock(seconds: programme.totalDurationSeconds)) · "
            + "\(DiscoverFormat.countText(musicCount, singular: "track")) · "
            + "\(DiscoverFormat.countText(spokenCount, singular: "spoken segment"))"
    }

    /// Live playback of the built programme: local music files in order,
    /// with the host's spoken lines synthesized only when the toggle is on.
    /// Always starts from an explicit press (§7.4).
    private var playbackSection: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(
                title: "Live Playback",
                subtitle: "Plays the programme’s music files on this Mac, in order. Spoken host lines use the Mac’s voice."
            )

            Toggle("Spoken host", isOn: $spokenHost)
                .toggleStyle(.switch)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)

            HStack(spacing: 10) {
                DiscoverActionButton(
                    title: audioPlayer.isPaused ? "Resume" : "Play",
                    systemImage: audioPlayer.isPaused ? "playpause" : "play",
                    action: playProgramme
                )
                .disabled(audioPlayer.isPlaying || programme == nil)

                DiscoverActionButton(title: "Pause", systemImage: "pause",
                                     action: { audioPlayer.pause() })
                    .disabled(!audioPlayer.isPlaying)

                DiscoverActionButton(title: "Next", systemImage: "forward",
                                     action: { audioPlayer.nextSegment() })
                    .disabled(audioPlayer.programmeIndex == nil)

                DiscoverActionButton(title: "Stop", systemImage: "stop",
                                     action: { audioPlayer.stop() })
                    .disabled(audioPlayer.programmeIndex == nil && !audioPlayer.isPlaying)
            }

            if let title = audioPlayer.nowPlayingTitle {
                HStack(spacing: 8) {
                    DiscoverBadge(text: "On air", accent: store.accent.color)
                    DiscoverMetaText("Now playing segment: \(title)")
                    if let index = audioPlayer.programmeIndex {
                        DiscoverMetaText("(\(index + 1) of \(audioPlayer.programmeSegmentCount))")
                    }
                }
            }

            DiscoverStatusNote(message: audioPlayer.lastError)
        }
    }

    private func playProgramme() {
        guard let programme else { return }
        if audioPlayer.isPaused {
            audioPlayer.resume()
            return
        }
        let root = store.monitor.connectedDevice?.mountURL
        var byPath: [String: Track] = [:]
        for track in store.libraryTracks {
            byPath[track.path] = track
        }
        var segments: [DiscoverAudioSegment] = []
        var skipped = 0
        for segment in programme.segments {
            if segment.kind == .musicTrack {
                guard let path = segment.trackPath,
                      let track = byPath[path],
                      let url = LibraryMedia.fileURL(for: track, deviceRoot: root) else {
                    skipped += 1
                    continue
                }
                segments.append(.audio(url: url, title: segment.title))
            } else if let script = segment.spokenScript,
                      !script.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                segments.append(.spoken(text: script, title: segment.title))
            }
        }
        guard !segments.isEmpty else {
            statusMessage = "No playable audio — the programme’s music files aren’t reachable on disk."
            return
        }
        audioPlayer.playProgramme(segments: segments, spokenHost: spokenHost)
        if skipped > 0 {
            let noun = skipped == 1 ? "segment" : "segments"
            statusMessage = "\(skipped) \(noun) skipped — the audio file isn’t reachable."
        } else {
            statusMessage = nil
        }
    }

    private func buildProgramme() {
        guard !isBuilding else { return }
        guard readiness.isReady else {
            statusMessage = readiness.blockedNote
            return
        }
        isBuilding = true
        statusMessage = nil
        let tracks = store.libraryTracks
        let loadedInfos = infos
        let title = showTitle
        let theme = themeDescription
        let minutes = targetMinutes
        let jingles = includeJingles

        Task { @MainActor in
            defer { isBuilding = false }
            var inputs: [RadioTrackInput] = []
            inputs.reserveCapacity(tracks.count)
            for track in tracks {
                if Task.isCancelled { return }
                let info = loadedInfos[track.contentHash]
                let profile = await store.sonicDNA(for: track)
                let fallbackName = URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
                let titleText = info?.displayTitle
                    ?? (fallbackName.isEmpty ? track.path : fallbackName)
                inputs.append(RadioTrackInput(
                    hash: profile?.hash ?? track.contentHash.contentHashLow,
                    hashHex: track.contentHash.hex,
                    title: titleText,
                    artist: info?.artist ?? "",
                    album: info?.album ?? "",
                    year: nil,
                    path: track.path,
                    durationSeconds: info?.durationSeconds ?? 0,
                    dna: profile,
                    editorialNote: nil
                ))
            }

            let built = DenPodRadio.buildProgramme(
                title: title,
                theme: theme,
                tracks: inputs,
                targetMinutes: minutes,
                includeJingles: jingles
            )
            programme = built
            if built.segments.isEmpty {
                statusMessage = "No tracks fit in that running time."
            } else {
                statusMessage = "Built “\(built.showTitle)” — \(DiscoverFormat.countText(built.segments.count, singular: "segment")), \(DiscoverFormat.clock(seconds: built.totalDurationSeconds))."
            }
        }
    }

    private func saveM3U(_ programme: RadioProgramme) {
        let text = programme.exportM3U()
        let panel = NSSavePanel()
        panel.title = "Save Radio Playlist"
        panel.prompt = "Save M3U"
        panel.canCreateDirectories = true
        let stem = DiscoverFormat.safeName(programme.showTitle, fallback: "DenPod Radio")
        panel.nameFieldStringValue = "\(stem).m3u"
        if let type = UTType(filenameExtension: "m3u") {
            panel.allowedContentTypes = [type]
        } else {
            panel.allowedContentTypes = [.plainText]
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try Data(text.utf8).write(to: url, options: .atomic)
            statusMessage = "Saved \(url.lastPathComponent)."
        } catch {
            statusMessage = "Couldn’t save the M3U: \(error.localizedDescription)"
        }
    }

    private func addToPlaylists(_ programme: RadioProgramme) {
        let paths = programme.segments.compactMap { segment -> String? in
            guard segment.kind == .musicTrack else { return nil }
            return segment.trackPath
        }
        guard !paths.isEmpty else {
            statusMessage = "The programme has no music tracks to add."
            return
        }
        let name = DiscoverFormat.safeName(programme.showTitle, fallback: "DenPod Radio")
        let alreadyExists = store.playlists.contains {
            $0.name.caseInsensitiveCompare(name) == .orderedSame
        }
        store.addPlaylist(name: name, trackPaths: paths)
        if alreadyExists {
            statusMessage = "A playlist named “\(name)” already exists."
        } else if store.playlists.contains(where: { $0.name == name }) {
            statusMessage = "Added “\(name)” to your playlists with \(paths.count) tracks."
        } else {
            statusMessage = "Couldn’t add the playlist."
        }
    }
}
