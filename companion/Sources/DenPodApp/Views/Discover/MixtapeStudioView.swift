// DenPod companion — Mixtape Studio.
//
// Design a cassette: title, message, theme and length, then build Side A and
// Side B with a live C46–C120 tape gauge. Export the design as a portable
// `.denpod-mixtape` JSON document.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

private extension CassetteTheme {
    var displayName: String {
        switch self {
        case .creamPaper: return "Cream Paper"
        case .smokedWalnut: return "Smoked Walnut"
        case .terracotta: return "Terracotta"
        case .cobalt: return "Cobalt"
        case .studioBlack: return "Studio Black"
        }
    }
}

struct MixtapeStudioView: View {
    private enum MixtapeSide {
        case a
        case b
    }

    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]
    let isLoadingLibrary: Bool

    @State private var document = MixtapeDocument(title: "Untitled Mixtape")
    @State private var selectedTrackHash: ContentHash?
    @State private var statusMessage: String?
    @State private var isShowingArchiveExport = false
    @State private var archiveExportSubject: ArchiveExportSubject?
    @State private var savedMixtapeURLs: [URL] = []

    /// The directory saved `.denpod-mixtape` files live in, matching the
    /// companion's On-the-Go import destination.
    private var mixtapesDirectory: URL {
        let support = FileManager.default.urls(
            for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        return support.appendingPathComponent("DenPod", isDirectory: true)
            .appendingPathComponent("Mixtapes", isDirectory: true)
    }

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    /// DJ2: adding a track captures its tags and duration from `infos`.
    private var readiness: DiscoverLibraryReadiness {
        DiscoverLibraryReadiness(isLoading: isLoadingLibrary,
                                 trackCount: store.libraryTracks.count)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                DiscoverIntro(
                    title: "Mixtape Studio",
                    subtitle: "Design a cassette: title, message, theme and length, then build Side A and Side B. The tape gauge shows how much room is left on each side."
                )
                designSection
                addTrackSection
                sidesSection
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task {
            ensureTrackSelection()
            reloadSavedMixtapes()
        }
        .onChange(of: infos.count) { _, _ in
            ensureTrackSelection()
        }
        .sheet(isPresented: $isShowingArchiveExport) {
            if let subject = archiveExportSubject {
                ArchiveExportSheet(subject: subject)
            }
        }
    }

    private var designSection: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "Cassette Design")

            DiscoverField("Title") {
                TextField("Mixtape title", text: $document.title)
                    .discoverInputField()
                    .frame(maxWidth: 460)
            }

            DiscoverField("Personal message") {
                TextField("A note for the listener…",
                          text: $document.personalMessage,
                          axis: .vertical)
                    .discoverInputField()
                    .lineLimit(2...5)
                    .frame(maxWidth: 460)
            }

            HStack(alignment: .top, spacing: 20) {
                DiscoverField("Cassette length") {
                    Picker("Cassette length", selection: $document.length) {
                        ForEach(CassetteLength.allCases, id: \.self) { length in
                            Text(cassetteLengthLabel(length)).tag(length)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 240, alignment: .leading)
                    .accessibilityLabel("Cassette length")
                }

                DiscoverField("Cassette theme") {
                    Picker("Cassette theme", selection: $document.theme) {
                        ForEach(CassetteTheme.allCases, id: \.self) { theme in
                            Text(theme.displayName).tag(theme)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 240, alignment: .leading)
                    .accessibilityLabel("Cassette theme")
                }
            }
        }
    }

    private var addTrackSection: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "Add a Track")

            if orderedTracks.isEmpty {
                DiscoverEmptyState(
                    title: "No tracks yet",
                    message: "Add music to your library to build a mixtape."
                )
                DiscoverStatusNote(message: statusMessage)
            } else {
                DiscoverTrackPicker(
                    label: "Library track",
                    selection: $selectedTrackHash,
                    tracks: orderedTracks,
                    includeDuration: true,
                    maxWidth: 460,
                    filterable: true
                )

                DiscoverActionFooter(note: statusMessage) {
                    DiscoverActionButton(title: "Add to Side A",
                                         systemImage: "plus") {
                        addSelectedTrack(to: .a)
                    }
                    .disabled(selectedTrackHash == nil || !readiness.isReady)

                    DiscoverActionButton(title: "Add to Side B",
                                         systemImage: "plus") {
                        addSelectedTrack(to: .b)
                    }
                    .disabled(selectedTrackHash == nil || !readiness.isReady)
                }
                if let pendingNote = readiness.pendingNote {
                    DiscoverStatusNote(message: pendingNote)
                }
            }
        }
    }

    private var sidesSection: some View {
        VStack(alignment: .leading, spacing: 0) {
            DiscoverBlock(spacing: 18) {
                CassetteTapeView(document: document, accent: store.accent.color)

                VStack(alignment: .leading, spacing: 14) {
                    sideList(title: "Side A", specs: document.sideA, side: .a)
                    sideList(title: "Side B", specs: document.sideB, side: .b)
                }

                HStack(alignment: .firstTextBaseline) {
                    Text("Total \(DiscoverFormat.clock(seconds: document.sideADurationSeconds + document.sideBDurationSeconds))")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .monospacedDigit()

                    Spacer(minLength: 12)

                    DiscoverActionButton(title: "Open .denpod-mixtape…",
                                         systemImage: "square.and.arrow.down",
                                         action: openMixtape)

                    DiscoverActionButton(title: "Export .denpod-mixtape",
                                         systemImage: "square.and.arrow.up",
                                         action: exportMixtape)

                    DiscoverActionButton(title: "Export Archive & PDF Booklet…",
                                         systemImage: "archivebox",
                                         action: exportArchive)
                        .disabled(document.sideA.isEmpty && document.sideB.isEmpty)
                }
            }

            savedMixtapesSection
        }
    }

    /// M8: a calm list of previously saved `.denpod-mixtape` files so
    /// On-the-Go imports and earlier exports are immediately openable.
    private var savedMixtapesSection: some View {
        DiscoverBlock(spacing: 10) {
            DiscoverBlockHeader(title: "Saved Mixtapes") {
                DiscoverMetaText(DiscoverFormat.countText(savedMixtapeURLs.count, singular: "mixtape"))
            }

            if savedMixtapeURLs.isEmpty {
                DiscoverEmptyState(
                    title: "No saved mixtapes yet",
                    message: "Export a mixtape or import one from On-the-Go to see it here."
                )
            } else {
                ForEach(savedMixtapeURLs, id: \.path) { url in
                    HStack(alignment: .firstTextBaseline, spacing: 12) {
                        Text(url.deletingPathExtension().lastPathComponent)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)
                            .lineLimit(1)
                        Spacer(minLength: 12)
                        DiscoverActionButton(title: "Open", small: true) {
                            openMixtape(at: url)
                        }
                    }
                    .padding(.vertical, 4)
                }
            }
        }
    }

    private func sideList(title: String,
                          specs: [MixtapeTrackSpec],
                          side: MixtapeSide) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline) {
                Text(title)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                DiscoverMetaText(DiscoverFormat.countText(specs.count, singular: "track"))
            }

            if specs.isEmpty {
                DiscoverStatusNote(message: "No tracks on \(title) yet.")
            } else {
                ForEach(Array(specs.enumerated()), id: \.offset) { index, spec in
                    specRow(spec, index: index, side: side)
                }
            }
        }
    }

    private func specRow(_ spec: MixtapeTrackSpec,
                         index: Int,
                         side: MixtapeSide) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            Text("\(index + 1)")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .monospacedDigit()
                .frame(width: 22, alignment: .trailing)

            VStack(alignment: .leading, spacing: 2) {
                Text(spec.title)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Text(spec.artist.isEmpty ? "Unknown artist" : spec.artist)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }

            Spacer(minLength: 12)

            Text(DiscoverFormat.clock(seconds: spec.durationSeconds))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .monospacedDigit()

            DiscoverActionButton(title: "Remove", small: true) {
                removeTrack(at: index, from: side)
            }
            .accessibilityLabel("Remove \(spec.title) from \(side == .a ? "Side A" : "Side B")")
        }
        .padding(.vertical, 3)
    }

    private func cassetteLengthLabel(_ length: CassetteLength) -> String {
        "C\(length.rawValue) — \(length.sideLimitSeconds / 60) min per side"
    }

    private func ensureTrackSelection() {
        let tracks = orderedTracks
        if let selectedTrackHash,
           tracks.contains(where: { $0.track.contentHash == selectedTrackHash }) {
            return
        }
        selectedTrackHash = tracks.first?.track.contentHash
    }

    private func addSelectedTrack(to side: MixtapeSide) {
        guard readiness.isReady else {
            statusMessage = readiness.blockedNote
            return
        }
        guard let hash = selectedTrackHash,
              let info = orderedTracks.first(where: { $0.track.contentHash == hash }) else {
            statusMessage = "Choose a track first."
            return
        }
        let spec = MixtapeTrackSpec(
            title: info.displayTitle,
            artist: info.artist,
            album: info.albumValue,
            durationSeconds: info.durationSeconds,
            contentHashHex: info.track.contentHash.hex,
            transitionNote: nil
        )
        switch side {
        case .a:
            if document.sideA.contains(where: { $0.contentHashHex == spec.contentHashHex }) {
                statusMessage = "That track is already on Side A."
                return
            }
            document.sideA.append(spec)
            statusMessage = "Added “\(info.displayTitle)” to Side A."
        case .b:
            if document.sideB.contains(where: { $0.contentHashHex == spec.contentHashHex }) {
                statusMessage = "That track is already on Side B."
                return
            }
            document.sideB.append(spec)
            statusMessage = "Added “\(info.displayTitle)” to Side B."
        }
    }

    private func removeTrack(at index: Int, from side: MixtapeSide) {
        switch side {
        case .a:
            guard document.sideA.indices.contains(index) else { return }
            document.sideA.remove(at: index)
        case .b:
            guard document.sideB.indices.contains(index) else { return }
            document.sideB.remove(at: index)
        }
    }

    private func reloadSavedMixtapes() {
        let manager = FileManager.default
        guard let contents = try? manager.contentsOfDirectory(
            at: mixtapesDirectory,
            includingPropertiesForKeys: [.isRegularFileKey],
            options: [.skipsHiddenFiles])
        else {
            savedMixtapeURLs = []
            return
        }
        savedMixtapeURLs = contents
            .filter { $0.pathExtension == "denpod-mixtape" }
            .sorted { $0.lastPathComponent.localizedStandardCompare($1.lastPathComponent) == .orderedAscending }
    }

    /// M8: open a `.denpod-mixtape` file chosen through a panel.
    private func openMixtape() {
        let panel = NSOpenPanel()
        panel.title = "Open Mixtape"
        panel.prompt = "Open"
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.allowedContentTypes = [.init(filenameExtension: "denpod-mixtape") ?? .json]
        panel.directoryURL = mixtapesDirectory
        guard panel.runModal() == .OK, let url = panel.url else { return }
        openMixtape(at: url)
    }

    /// Load a `.denpod-mixtape` file into the studio.
    private func openMixtape(at url: URL) {
        do {
            let data = try Data(contentsOf: url)
            document = try MixtapeDocument.importData(data)
            statusMessage = "Opened “\(document.title)”."
            ensureTrackSelection()
        } catch {
            statusMessage = "Couldn’t open the mixtape: \(error.localizedDescription)"
        }
    }

    private func exportMixtape() {
        do {
            let data = try document.exportData()
            let panel = NSSavePanel()
            panel.title = "Export Mixtape"
            panel.prompt = "Export"
            panel.canCreateDirectories = true
            let stem = DiscoverFormat.safeName(document.title, fallback: "Mixtape")
            panel.nameFieldStringValue = "\(stem).denpod-mixtape"
            guard panel.runModal() == .OK, let url = panel.url else { return }
            try data.write(to: url, options: .atomic)
            statusMessage = "Exported \(url.lastPathComponent)."
            reloadSavedMixtapes()
        } catch {
            statusMessage = "Couldn’t export the mixtape: \(error.localizedDescription)"
        }
    }

    private func exportArchive() {
        Task {
            let tracks = await ArchiveTrackInputResolver.resolve(
                mixtape: document, store: store, infos: infos)
            // Transition cues are matched by content hash at export time; the
            // studio does not plan them itself, so the archive carries an
            // empty cue list unless the document's own transition notes
            // supply one.
            archiveExportSubject = .mixtape(
                document: document,
                tracks: tracks,
                transitionCues: [])
            isShowingArchiveExport = true
        }
    }
}

// MARK: - Cassette tape visualization

private struct CassetteTapeView: View {
    let document: MixtapeDocument
    let accent: Color

    private var displayTitle: String {
        let trimmed = document.title.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? "Untitled Mixtape" : trimmed
    }

    private var displayMessage: String {
        document.personalMessage.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private var limit: Int { document.length.sideLimitSeconds }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text(displayTitle)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Spacer(minLength: 12)
                DiscoverBadge(text: "C\(document.length.rawValue)", accent: accent)
                Text(document.theme.displayName)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if !displayMessage.isEmpty {
                Text(displayMessage)
                    .font(DenPodTheme.bodySerifFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(2)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack(alignment: .top, spacing: 20) {
                sideGauge(label: "Side A",
                          seconds: document.sideADurationSeconds,
                          limit: limit)
                sideGauge(label: "Side B",
                          seconds: document.sideBDurationSeconds,
                          limit: limit)
            }
        }
        .padding(14)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 12))
        .overlay {
            RoundedRectangle(cornerRadius: 12)
                .stroke(DenPodTheme.hairline.opacity(0.65), lineWidth: 1)
        }
    }

    private func sideGauge(label: String, seconds: Int, limit: Int) -> some View {
        VStack(alignment: .leading, spacing: 5) {
            HStack(alignment: .firstTextBaseline) {
                Text(label)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 8)
                Text("\(DiscoverFormat.clock(seconds: seconds)) / \(DiscoverFormat.clock(seconds: limit))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(seconds > limit ? DenPodTheme.roomEmpty : DenPodTheme.muted)
                    .monospacedDigit()
            }

            DiscoverMeter(seconds: seconds,
                          limit: limit,
                          accent: accent,
                          label: "\(label) duration")

            if seconds > limit {
                Text("Over by \(DiscoverFormat.clock(seconds: seconds - limit))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
            } else {
                Text("\(DiscoverFormat.clock(seconds: max(0, limit - seconds))) free")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}
