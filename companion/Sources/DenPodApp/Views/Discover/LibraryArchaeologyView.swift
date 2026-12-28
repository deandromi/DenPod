// DenPod companion — Library Archaeology.
//
// Ask the companion to look for missing tracks, mismatched covers, duplicate
// recordings, distinct masterings, suspected upsampling and damaged audio.
// The scan is read-only: original files are never written, renamed, moved or
// modified.

import Foundation
import SwiftUI
import DenPodCompanion

public struct LibraryArchaeologyView: View {
    @Environment(CompanionStore.self) private var store

    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]
    @State private var profiles: [ContentHash: SonicDNA] = [:]
    @State private var deepCheck = false
    @State private var isScanning = false
    @State private var isLoading = true
    @State private var report: ArchaeologyReport?
    @State private var statusMessage: String?

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro

                if store.libraryTracks.isEmpty {
                    emptyState
                } else {
                    scanControls
                    reportSection
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task(id: store.libraryTracks) {
            await loadLibrary()
        }
    }

    // MARK: - Sections

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Library Archaeology")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Look for missing tracks, mismatched covers, duplicates, distinct masterings, suspected upsampling and damaged audio. Review the findings before deciding what to do; the scan never changes a file.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            Text("Original files stay untouched: nothing here writes, renames, moves or deletes them.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .padding(.top, 4)
        }
        .padding(.horizontal, 28)
        .padding(.top, 20)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var scanControls: some View {
        VStack(alignment: .leading, spacing: 12) {
            Toggle("Deep audio check (upsampling and file integrity)", isOn: $deepCheck)
                .toggleStyle(.switch)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Deep check opens each reachable audio file for reading only: it tests decodability and looks for suspect upsampling. Metadata checks run either way.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(spacing: 10) {
                Button {
                    scan()
                } label: {
                    Text(isScanning ? "Scanning…" : "Scan Library")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(isScanning || isLoading)

                if isScanning {
                    ProgressView().controlSize(.small)
                    Text("Scanning \(store.libraryTracks.count) tracks…")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            if !profiles.isEmpty {
                Text("Uses \(profiles.count) cached Sonic DNA profiles for duplicate and mastering checks.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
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

    @ViewBuilder
    private var reportSection: some View {
        if let report {
            summaryBlock(report)

            if report.findings.isEmpty {
                Text("No findings to group. Run the scan again after changing the library or enabling the deep audio check.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.horizontal, 28)
                    .padding(.vertical, 18)
                    .frame(maxWidth: .infinity, alignment: .leading)
            } else {
                ForEach(ArchaeologyCategory.allCases.filter { categoryCount($0, in: report) > 0 },
                         id: \.self) { category in
                    categoryBlock(category, report: report)
                }
            }
        } else if !isScanning {
            VStack(alignment: .leading, spacing: 6) {
                Text("No report yet")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text("Choose whether to run the deep audio check, then scan the library. Findings appear here in plain English.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 22)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
    }

    private func summaryBlock(_ report: ArchaeologyReport) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Report")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(report.summaryText)
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            HStack(spacing: 18) {
                severityCount(.critical, in: report)
                severityCount(.warning, in: report)
                severityCount(.info, in: report)
            }

            Text("Original files were only read; they remain untouched.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func severityCount(_ severity: ArchaeologySeverity,
                               in report: ArchaeologyReport) -> some View {
        let count = report.findings.filter { $0.severity == severity }.count
        return Text("\(severity.rawValue.capitalized): \(count)")
            .font(DenPodTheme.metaFont)
            .foregroundStyle(severityColor(severity))
    }

    private func categoryCount(_ category: ArchaeologyCategory,
                               in report: ArchaeologyReport) -> Int {
        report.countsByCategory[category] ?? 0
    }

    private func findings(for category: ArchaeologyCategory,
                          in report: ArchaeologyReport) -> [ArchaeologyFinding] {
        report.findings
            .filter { $0.category == category }
            .sorted { lhs, rhs in
                if lhs.severity != rhs.severity { return lhs.severity > rhs.severity }
                return lhs.title < rhs.title
            }
    }

    private func categoryBlock(_ category: ArchaeologyCategory,
                               report: ArchaeologyReport) -> some View {
        let count = categoryCount(category, in: report)
        let items = findings(for: category, in: report)
        return VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text(category.displayName)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Spacer(minLength: 12)

                Text(DiscoverFormat.countText(count, singular: "finding"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            ForEach(items) { finding in
                findingBlock(finding)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func findingBlock(_ finding: ArchaeologyFinding) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                Text(finding.severity.rawValue.capitalized)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(severityColor(finding.severity))
                    .frame(minWidth: 52, alignment: .leading)

                Text(finding.title)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text(finding.explanation)
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if !finding.affectedPaths.isEmpty {
                VStack(alignment: .leading, spacing: 1) {
                    ForEach(Array(finding.affectedPaths.prefix(4).enumerated()),
                            id: \.offset) { _, path in
                        Text(path)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                            .truncationMode(.middle)
                    }

                    if finding.affectedPaths.count > 4 {
                        Text("+\(finding.affectedPaths.count - 4) more files")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }
                .padding(.top, 2)
            }
        }
        .padding(.vertical, 6)
    }

    private func severityColor(_ severity: ArchaeologySeverity) -> Color {
        switch severity {
        case .critical: return DenPodTheme.roomEmpty
        case .warning: return store.accent.color
        case .info: return DenPodTheme.muted
        }
    }

    private var emptyState: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Nothing to scan yet")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Add music to your library, then run a scan. The check only reads the library and its reachable files.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 28)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - Loading and scanning

    @MainActor
    private func loadLibrary() async {
        isLoading = true
        let tracks = store.libraryTracks
        let root = store.monitor.connectedDevice?.mountURL
        let loaded = await DiscoverLibrary.loadInfos(for: tracks, deviceRoot: root)
        guard !Task.isCancelled else { return }
        infos = loaded

        let loadedProfiles = await DiscoverLibrary.cachedProfiles(for: tracks, store: store)
        guard !Task.isCancelled else { return }
        profiles = loadedProfiles

        report = nil
        statusMessage = nil
        isLoading = false
    }

    private func scan() {
        guard !isScanning else { return }
        isScanning = true
        statusMessage = nil
        let tracks = store.libraryTracks
        let root = store.monitor.connectedDevice?.mountURL
        let deep = deepCheck
        let loadedInfos = infos
        let loadedProfiles = profiles

        Task { @MainActor in
            defer { isScanning = false }

            var inputs: [ArchaeologyTrackInput] = []
            inputs.reserveCapacity(tracks.count)
            for track in tracks {
                let info = loadedInfos[track.contentHash]
                let rawTitle = info?.title.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                let rawArtist = info?.artist.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                let rawAlbum = info?.album.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                let rawAlbumArtist = info?.albumArtist.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                let duration = info.flatMap { $0.durationMS > 0 ? Int($0.durationMS) : nil }
                let fileURL: URL? = deep
                    ? LibraryMedia.fileURL(for: track, deviceRoot: root)
                    : nil

                inputs.append(ArchaeologyTrackInput(
                    contentHash: track.contentHash,
                    path: track.path,
                    title: rawTitle.isEmpty ? nil : rawTitle,
                    artist: rawArtist.isEmpty ? nil : rawArtist,
                    album: rawAlbum.isEmpty ? nil : rawAlbum,
                    albumArtist: rawAlbumArtist.isEmpty ? nil : rawAlbumArtist,
                    trackNumber: info?.trackNumber,
                    trackTotal: info?.trackTotal,
                    discNumber: info?.discNumber,
                    discTotal: info?.discTotal,
                    durationMS: duration,
                    sampleRateHz: track.sampleRate,
                    coverHash: info?.coverHash,
                    sonicDNA: loadedProfiles[track.contentHash],
                    fileURL: fileURL
                ))
            }

            let scanned = await Task.detached(priority: .userInitiated) {
                LibraryArchaeology.scan(inputs, checkAudioFiles: deep)
            }.value

            guard !Task.isCancelled else { return }
            report = scanned
            statusMessage = scanned.summaryText
        }
    }
}
