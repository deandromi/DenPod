// DenPod companion — museum archive export sheet.
//
// One flat editorial sheet for exporting either a mixtape or a time capsule
// as a portable archive folder: audio (copied or referenced), an extended
// M3U, liner notes, the transition plan, a SHA-256 manifest and the museum
// PDF booklet. The sheet follows the Discover design language — serif
// headings, hairline dividers, generous whitespace, no rounded cards, no
// shadows, no pills — and runs the exporter off the main actor so a large
// copy never blocks the window.

import AppKit
import Foundation
import SwiftUI
import DenPodCompanion

/// What the sheet exports: a mixtape document with its resolved tracks and
/// transition cues, or a time capsule snapshot with its resolved tracks.
enum ArchiveExportSubject: Sendable {
    case mixtape(document: MixtapeDocument,
                 tracks: [ArchiveTrackInput],
                 transitionCues: [TransitionCue])
    case timeCapsule(snapshot: TimeCapsuleSnapshot,
                     tracks: [ArchiveTrackInput])

    var title: String {
        switch self {
        case .mixtape(let document, _, _): return document.title
        case .timeCapsule(let snapshot, _): return snapshot.label
        }
    }

    var kindLabel: String {
        switch self {
        case .mixtape: return "Mixtape"
        case .timeCapsule: return "Time Capsule"
        }
    }

    var trackCount: Int {
        switch self {
        case .mixtape(let document, _, _):
            return document.sideA.count + document.sideB.count
        case .timeCapsule(let snapshot, _):
            return snapshot.tracks.count
        }
    }

    /// The clean subfolder name the archive is written into, derived from
    /// the document title with path-hostile characters replaced.
    var suggestedFolderName: String {
        DiscoverFormat.safeName(title, fallback: kindLabel)
    }
}

struct ArchiveExportSheet: View {
    let subject: ArchiveExportSubject

    @Environment(\.dismiss) private var dismiss

    @State private var audioMode: AudioExportMode = .copyAudio
    @State private var includePDFBooklet = true
    @State private var includeLinerNotes = true
    @State private var includeTransitionsJSON = true
    @State private var includeManifest = true
    @State private var isExporting = false
    @State private var result: ArchiveExportResult?
    @State private var errorMessage: String?

    /// L12: only offer the transitions toggle when the mixtape actually
    /// carries cues; otherwise show a calm note instead of a dead toggle.
    private var showsTransitionsToggle: Bool {
        if case .mixtape(_, _, let cues) = subject { return !cues.isEmpty }
        return false
    }

    /// L12: a calm explanation shown when a mixtape has no transition cues.
    private var showsNoTransitionsNote: Bool {
        if case .mixtape(_, _, let cues) = subject { return cues.isEmpty }
        return false
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                header
                audioModeSection
                inclusionsSection
                destinationSection
                if let result {
                    completionSection(result)
                }
                if let errorMessage {
                    errorSection(errorMessage)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .frame(minWidth: 520, minHeight: 480)
    }

    // MARK: - header

    private var header: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Export Archive")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("\(subject.kindLabel) · “\(subject.title)” · "
                + "\(DiscoverFormat.countText(subject.trackCount, singular: "track"))")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 22)
        .padding(.bottom, 16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - audio mode

    private var audioModeSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Audio")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Picker("Audio mode", selection: $audioMode) {
                Text("Copy Audio Files").tag(AudioExportMode.copyAudio)
                Text("Playlist Only (Relative Paths)").tag(AudioExportMode.m3uRelativePathsOnly)
                Text("Booklet & Notes Only").tag(AudioExportMode.noAudio)
            }
            .labelsHidden()
            .pickerStyle(.radioGroup)
            .accessibilityLabel("Audio mode")

            Text(audioModeDescription)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var audioModeDescription: String {
        switch audioMode {
        case .copyAudio:
            return "Each track’s audio file is copied into an Audio folder beside the document."
        case .m3uRelativePathsOnly:
            return "No audio is copied; the playlist points at the original files by relative path."
        case .noAudio:
            return "No audio and no playlist — the booklet, notes and manifest only."
        }
    }

    // MARK: - inclusions

    private var inclusionsSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Include")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Toggle("Museum PDF Booklet", isOn: $includePDFBooklet)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)

            Toggle("Liner Notes (.txt)", isOn: $includeLinerNotes)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)

            if showsTransitionsToggle {
                Toggle("Transitions JSON", isOn: $includeTransitionsJSON)
                    .toggleStyle(.checkbox)
                    .font(DenPodTheme.infoFont)
            } else if showsNoTransitionsNote {
                Text("No transition cues planned for this mixtape")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            Toggle("SHA-256 Manifest", isOn: $includeManifest)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - destination and export

    private var destinationSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Destination")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("The archive is written into a new folder named “\(subject.suggestedFolderName)” inside the folder you choose.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(spacing: 10) {
                DiscoverActionButton(
                    title: isExporting ? "Exporting…" : "Choose Destination & Export…",
                    systemImage: "square.and.arrow.up",
                    isBusy: isExporting
                ) {
                    chooseDestinationAndExport()
                }
                .disabled(isExporting || subject.trackCount == 0)

                Button("Cancel") { dismiss() }
                    .buttonStyle(.glass)
                    .controlSize(.regular)
                    .font(DenPodTheme.infoFont)
                    .disabled(isExporting)
            }

            if subject.trackCount == 0 {
                DiscoverStatusNote(message: "This \(subject.kindLabel.lowercased()) has no tracks to export.")
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - completion

    private func completionSection(_ result: ArchiveExportResult) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Export Complete")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 4) {
                summaryLine("Folder", result.outputDirectory.lastPathComponent)
                summaryLine("Tracks exported",
                            DiscoverFormat.countText(result.exportedTrackCount, singular: "track"))
                if result.skippedMissingAudioCount > 0 {
                    summaryLine("Audio missing",
                                DiscoverFormat.countText(result.skippedMissingAudioCount, singular: "track"))
                }
                if let pdfURL = result.pdfURL {
                    summaryLine("PDF booklet", pdfURL.lastPathComponent)
                }
                if let m3uURL = result.m3uURL {
                    summaryLine("Playlist", m3uURL.lastPathComponent)
                }
                if let manifestURL = result.manifestURL {
                    summaryLine("Manifest", manifestURL.lastPathComponent)
                }
                summaryLine("Total size", formatBytes(result.totalBytes))
            }

            HStack(spacing: 10) {
                DiscoverActionButton(title: "Reveal in Finder",
                                     systemImage: "folder") {
                    NSWorkspace.shared.activateFileViewerSelecting(
                        [result.outputDirectory])
                }

                Button("Done") { dismiss() }
                    .buttonStyle(.glass)
                    .controlSize(.regular)
                    .font(DenPodTheme.infoFont)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func summaryLine(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 120, alignment: .leading)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .monospacedDigit()
        }
    }

    private func formatBytes(_ bytes: UInt64) -> String {
        let mb = Double(bytes) / 1_000_000.0
        if mb >= 1.0 {
            return String(format: "%.1f MB", mb)
        }
        let kb = Double(bytes) / 1_000.0
        if kb >= 1.0 {
            return String(format: "%.0f KB", kb)
        }
        return "\(bytes) bytes"
    }

    // MARK: - error

    private func errorSection(_ message: String) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Export Failed")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.roomEmpty)
            Text(message)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - export execution

    private func chooseDestinationAndExport() {
        let panel = NSOpenPanel()
        panel.title = "Choose Export Destination"
        panel.prompt = "Choose"
        panel.message = "The archive will be written into a new “\(subject.suggestedFolderName)” folder inside this directory."
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.allowsMultipleSelection = false
        panel.directoryURL = FileManager.default.urls(
            for: .musicDirectory, in: .userDomainMask).first

        guard panel.runModal() == .OK, let parentURL = panel.url else { return }

        // L13: if the derived subfolder already exists, pick a unique
        // suffixed name ("Title 2", "Title 3", …) so re-exporting never
        // fails with a raw error.
        var destination = parentURL.appendingPathComponent(
            subject.suggestedFolderName, isDirectory: true)
        var suffix = 2
        while FileManager.default.fileExists(atPath: destination.path) {
            destination = parentURL.appendingPathComponent(
                "\(subject.suggestedFolderName) \(suffix)", isDirectory: true)
            suffix += 1
        }
        runExport(to: destination)
    }

    private func runExport(to destination: URL) {
        isExporting = true
        errorMessage = nil
        result = nil

        let options = ArchiveExportOptions(
            audioMode: audioMode,
            includePDFBooklet: includePDFBooklet,
            includeLinerNotesText: includeLinerNotes,
            includeTransitionsJSON: includeTransitionsJSON,
            includeManifestJSON: includeManifest)

        let exportSubject = subject

        Task.detached(priority: .userInitiated) {
            let exporter = ArchiveExporter()
            do {
                let exportResult: ArchiveExportResult
                switch exportSubject {
                case .mixtape(let document, let tracks, let cues):
                    exportResult = try exporter.export(
                        mixtape: document,
                        tracks: tracks,
                        transitionCues: cues,
                        to: destination,
                        options: options)
                case .timeCapsule(let snapshot, let tracks):
                    exportResult = try exporter.export(
                        timeCapsule: snapshot,
                        tracks: tracks,
                        to: destination,
                        options: options)
                }
                await MainActor.run {
                    isExporting = false
                    result = exportResult
                }
            } catch {
                let message = (error as? LocalizedError)?.errorDescription
                    ?? error.localizedDescription
                await MainActor.run {
                    isExporting = false
                    errorMessage = message
                }
            }
        }
    }
}

// MARK: - track input resolution

/// Resolves the `ArchiveTrackInput` items for a list of content hashes
/// against the store's library: file URLs, cover art, years and personal
/// liner notes. Runs on the main actor because it reads the store.
@MainActor
enum ArchiveTrackInputResolver {

    /// Resolve one input per hash, in order. A hash with no reachable file
    /// still produces an input carrying whatever metadata is known, so the
    /// exporter can mark its audio as missing rather than dropping the track.
    static func resolve(hashes: [String],
                        store: CompanionStore,
                        infos: [ContentHash: DiscoverTrackInfo]) async -> [ArchiveTrackInput] {
        let deviceRoot = store.monitor.connectedDevice?.mountURL
        var inputs: [ArchiveTrackInput] = []
        inputs.reserveCapacity(hashes.count)

        for hex in hashes {
            let hash = ContentHash(hex.lowercased())
            let track = hash.flatMap { h in
                store.libraryTracks.first(where: { $0.contentHash == h })
            }
            let info = hash.flatMap { infos[$0] }
            let sourceURL: URL?
            if let track {
                sourceURL = LibraryMedia.fileURL(
                    for: track,
                    deviceRoot: deviceRoot,
                    sourceURL: store.sourceURL(for: track.contentHash))
            } else {
                sourceURL = nil
            }

            var coverData: Data?
            if let sourceURL {
                coverData = await CoverArt.imageData(for: sourceURL)
            }

            var trackNote: String?
            if let hex = hash?.hex {
                let subject = LinerNoteSubject.track(contentHashHex: hex)
                trackNote = store.personalLinerNotesStore.load(for: subject)?.story
            }

            inputs.append(ArchiveTrackInput(
                title: info?.displayTitle ?? "",
                artist: info?.artist ?? "",
                album: info?.albumValue,
                durationSeconds: info?.durationSeconds ?? 0,
                year: nil,
                trackNote: trackNote,
                sourceURL: sourceURL,
                coverImageData: coverData,
                sonicLabel: nil))
        }
        return inputs
    }

    /// Resolve inputs for a mixtape: one per spec across Side A then Side B,
    /// matching the exporter's one-to-one convention.
    static func resolve(mixtape: MixtapeDocument,
                        store: CompanionStore,
                        infos: [ContentHash: DiscoverTrackInfo]) async -> [ArchiveTrackInput] {
        let specs = mixtape.sideA + mixtape.sideB
        let hashes = specs.compactMap { spec -> String? in
            guard let hex = spec.contentHashHex?
                .trimmingCharacters(in: .whitespacesAndNewlines),
                  !hex.isEmpty else { return nil }
            return hex
        }
        // compactMap drops specs without a hash; rebuild positionally so the
        // array still corresponds one-to-one with sideA + sideB.
        var inputs: [ArchiveTrackInput] = []
        inputs.reserveCapacity(specs.count)
        let resolved = await resolve(hashes: hashes, store: store, infos: infos)
        var resolvedIndex = 0
        for spec in specs {
            let hasHash = spec.contentHashHex?
                .trimmingCharacters(in: .whitespacesAndNewlines)
                .isEmpty == false
            if hasHash, resolvedIndex < resolved.count {
                let item = resolved[resolvedIndex]
                resolvedIndex += 1
                inputs.append(ArchiveTrackInput(
                    title: item.title.isEmpty ? spec.title : item.title,
                    artist: item.artist.isEmpty ? spec.artist : item.artist,
                    album: item.album ?? spec.album,
                    durationSeconds: item.durationSeconds > 0
                        ? item.durationSeconds : spec.durationSeconds,
                    year: item.year,
                    trackNote: item.trackNote,
                    sourceURL: item.sourceURL,
                    coverImageData: item.coverImageData,
                    sonicLabel: item.sonicLabel))
            } else {
                inputs.append(ArchiveTrackInput(
                    title: spec.title,
                    artist: spec.artist,
                    album: spec.album,
                    durationSeconds: spec.durationSeconds))
            }
        }
        return inputs
    }

    /// Resolve inputs for a time capsule snapshot, in snapshot track order.
    static func resolve(snapshot: TimeCapsuleSnapshot,
                        store: CompanionStore,
                        infos: [ContentHash: DiscoverTrackInfo]) async -> [ArchiveTrackInput] {
        let hashes = snapshot.tracks.map { $0.contentHashHex }
        return await resolve(hashes: hashes, store: store, infos: infos)
    }
}
