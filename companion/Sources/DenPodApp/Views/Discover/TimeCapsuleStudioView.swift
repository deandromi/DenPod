// DenPod companion — Time Capsule.
//
// Capture a dated snapshot of the library's structure — tracks, playlists,
// listening play count and personal liner notes — and compare today's library
// with any saved snapshot. Snapshots are permanent local JSON files.

import Foundation
import SwiftUI
import DenPodCompanion

struct TimeCapsuleStudioView: View {
    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]
    let isLoadingLibrary: Bool

    private let capsuleStore = LibraryTimeCapsuleStore()
    private var notesStore: PersonalLinerNotesStore { store.personalLinerNotesStore }

    @State private var snapshots: [TimeCapsuleSnapshot] = []
    @State private var selectedSnapshotID: String?
    @State private var label = ""
    @State private var diff: TimeCapsuleDiff?
    @State private var statusMessage: String?
    @State private var isShowingArchiveExport = false
    @State private var archiveExportSubject: ArchiveExportSubject?

    /// DJ2: capture consumes `infos`, so it waits for metadata readiness.
    private var readiness: DiscoverLibraryReadiness {
        DiscoverLibraryReadiness(isLoading: isLoadingLibrary,
                                 trackCount: store.libraryTracks.count)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                DiscoverIntro(
                    title: "Time Capsule",
                    subtitle: "Capture a dated snapshot of your library’s tracks, playlists, play count and liner notes. Snapshots are permanent JSON files kept on this Mac."
                )
                captureSection
                snapshotsSection
                selectedSection
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task(id: infos.count) {
            reloadSnapshots()
        }
        .onChange(of: selectedSnapshotID) { _, _ in
            updateDiff()
        }
        // DJ7: the diff follows library and playlist changes even while this
        // room stays mounted hidden behind another studio tab.
        .onChange(of: store.libraryTracks) { _, _ in
            updateDiff()
        }
        .onChange(of: store.playlists) { _, _ in
            updateDiff()
        }
        .sheet(isPresented: $isShowingArchiveExport) {
            if let subject = archiveExportSubject {
                ArchiveExportSheet(subject: subject)
            }
        }
    }

    private var captureSection: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "Capture Today")

            DiscoverField("Label (optional)") {
                TextField("e.g. After the record fair", text: $label)
                    .discoverInputField()
                    .frame(maxWidth: 420)
            }

            if store.libraryTracks.isEmpty {
                DiscoverStatusNote(message: "Add music to your library before capturing a snapshot.")
            } else if let pendingNote = readiness.pendingNote {
                DiscoverStatusNote(message: pendingNote)
            }

            DiscoverActionFooter(note: statusMessage) {
                DiscoverActionButton(title: "Capture Snapshot",
                                     systemImage: "camera",
                                     action: captureSnapshot)
                    .disabled(!readiness.isReady)

                DiscoverMetaText(
                    "\(DiscoverFormat.countText(store.libraryTracks.count, singular: "track")) · \(DiscoverFormat.countText(store.playlists.count, singular: "playlist"))"
                )
            }
        }
    }

    private var snapshotsSection: some View {
        DiscoverBlock(spacing: 10) {
            DiscoverBlockHeader(title: "Saved Snapshots") {
                DiscoverMetaText(DiscoverFormat.countText(snapshots.count, singular: "snapshot"))
            }

            if snapshots.isEmpty {
                DiscoverEmptyState(
                    title: "No time capsules yet",
                    message: "Capture one to keep the shape of today’s library."
                )
            } else {
                ForEach(snapshots) { snapshot in
                    snapshotRow(snapshot)
                }
            }
        }
    }

    private func snapshotRow(_ snapshot: TimeCapsuleSnapshot) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            DiscoverSelectableRow(
                isSelected: selectedSnapshotID == snapshot.id,
                accent: store.accent.color,
                action: { selectedSnapshotID = snapshot.id }
            ) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(snapshot.label)
                        .font(DenPodTheme.nameFont)
                        .lineLimit(1)
                    DiscoverMetaText(snapshotSummary(snapshot))
                        .lineLimit(1)
                }
            }

            DiscoverActionButton(title: "Delete", small: true) {
                deleteSnapshot(snapshot)
            }
        }
        .padding(.vertical, 4)
    }

    @ViewBuilder
    private var selectedSection: some View {
        if let snapshot = snapshots.first(where: { $0.id == selectedSnapshotID }) {
            DiscoverBlock(spacing: 10) {
                Text(snapshot.label)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)

                DiscoverMetaText("Captured \(DiscoverFormat.shortDate(unixSeconds: snapshot.capturedAtUnixSeconds))")

                Text(snapshotSummary(snapshot))
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .monospacedDigit()

                HStack(spacing: 10) {
                    DiscoverActionButton(
                        title: "Export Capsule Archive & PDF…",
                        systemImage: "archivebox",
                        action: { exportArchive(snapshot) })
                        .disabled(snapshot.tracks.isEmpty)
                }

                if let diff {
                    diffView(diff)
                }
            }
        }
    }

    private func diffView(_ diff: TimeCapsuleDiff) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Compared with your library today")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            HStack(alignment: .top, spacing: 10) {
                DiscoverMetricBadge(
                    label: "Tracks",
                    value: "+\(diff.addedTracks.count) · −\(diff.removedTracks.count)"
                )
                DiscoverMetricBadge(
                    label: "Playlists",
                    value: "+\(diff.addedPlaylists.count) · −\(diff.removedPlaylists.count)"
                )
            }

            if diff.addedTracks.isEmpty && diff.removedTracks.isEmpty
                && diff.addedPlaylists.isEmpty && diff.removedPlaylists.isEmpty {
                DiscoverStatusNote(message: "No track or playlist changes since this snapshot.")
            } else {
                ForEach(Array(diff.addedTracks.prefix(5).enumerated()), id: \.offset) { _, track in
                    DiscoverMetaText("+ \(track.title) — \(track.artist)")
                        .lineLimit(1)
                }
                ForEach(Array(diff.removedTracks.prefix(5).enumerated()), id: \.offset) { _, track in
                    DiscoverMetaText("− \(track.title) — \(track.artist)")
                        .lineLimit(1)
                }
                ForEach(Array(diff.addedPlaylists.prefix(5).enumerated()), id: \.offset) { _, name in
                    DiscoverMetaText("+ Playlist “\(name)”")
                        .lineLimit(1)
                }
                ForEach(Array(diff.removedPlaylists.prefix(5).enumerated()), id: \.offset) { _, name in
                    DiscoverMetaText("− Playlist “\(name)”")
                        .lineLimit(1)
                }
            }
        }
        .padding(.top, 4)
    }

    private func snapshotSummary(_ snapshot: TimeCapsuleSnapshot) -> String {
        "\(DiscoverFormat.shortDate(unixSeconds: snapshot.capturedAtUnixSeconds)) · "
            + "\(DiscoverFormat.countText(snapshot.tracks.count, singular: "track")) · "
            + "\(DiscoverFormat.countText(snapshot.playlists.count, singular: "playlist")) · "
            + "\(DiscoverFormat.countText(snapshot.listeningPlayCount, singular: "play")) · "
            + DiscoverFormat.countText(snapshot.notes.count, singular: "note")
    }

    private func makeCurrentSnapshot() -> TimeCapsuleSnapshot {
        let tracks = store.libraryTracks.map { track -> TimeCapsuleTrack in
            let info = infos[track.contentHash]
            let title: String
            if let info {
                title = info.displayTitle
            } else {
                let name = URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
                title = name.isEmpty ? track.path : name
            }
            return TimeCapsuleTrack(
                contentHashHex: track.contentHash.hex,
                path: track.path,
                title: title,
                artist: info?.artist ?? "",
                album: info?.album ?? "",
                durationMS: info?.durationMS ?? 0
            )
        }

        var pathToHash: [String: String] = [:]
        for track in store.libraryTracks {
            pathToHash[track.path] = track.contentHash.hex
        }
        let playlists = store.playlists.map { playlist in
            TimeCapsulePlaylist(
                name: playlist.name,
                trackHashes: playlist.trackPaths.compactMap { pathToHash[$0] }
            )
        }
        return TimeCapsuleSnapshot(
            id: "current",
            label: "Current Library",
            capturedAtUnixSeconds: UInt64(Date().timeIntervalSince1970),
            tracks: tracks,
            playlists: playlists,
            listeningPlayCount: store.listeningHistory.totalPlayCount,
            notes: notesStore.allNotes()
        )
    }

    private func reloadSnapshots() {
        snapshots = capsuleStore.listSnapshots()
        if let selectedSnapshotID,
           !snapshots.contains(where: { $0.id == selectedSnapshotID }) {
            self.selectedSnapshotID = snapshots.first?.id
        }
        if selectedSnapshotID == nil {
            selectedSnapshotID = snapshots.first?.id
        }
        updateDiff()
    }

    private func updateDiff() {
        guard let selectedSnapshotID,
              let snapshot = snapshots.first(where: { $0.id == selectedSnapshotID }) else {
            diff = nil
            return
        }
        diff = LibraryTimeCapsuleStore.diff(from: snapshot, to: makeCurrentSnapshot())
    }

    private func captureSnapshot() {
        guard readiness.isReady else {
            statusMessage = readiness.blockedNote
            return
        }
        let trimmed = label.trimmingCharacters(in: .whitespacesAndNewlines)
        let finalLabel = trimmed.isEmpty
            ? "Library — \(DiscoverFormat.shortDate(unixSeconds: UInt64(Date().timeIntervalSince1970)))"
            : trimmed
        let current = makeCurrentSnapshot()
        do {
            let saved = try capsuleStore.capture(
                label: finalLabel,
                tracks: current.tracks,
                playlists: current.playlists,
                listeningPlayCount: current.listeningPlayCount,
                notes: current.notes
            )
            snapshots = capsuleStore.listSnapshots()
            selectedSnapshotID = saved.id
            label = ""
            updateDiff()
            statusMessage = "Captured “\(saved.label)” with \(DiscoverFormat.countText(saved.tracks.count, singular: "track"))."
        } catch {
            statusMessage = "Couldn’t capture the snapshot: \(error.localizedDescription)"
        }
    }

    private func deleteSnapshot(_ snapshot: TimeCapsuleSnapshot) {
        if capsuleStore.delete(id: snapshot.id) {
            snapshots = capsuleStore.listSnapshots()
            if selectedSnapshotID == snapshot.id {
                selectedSnapshotID = snapshots.first?.id
            }
            updateDiff()
            statusMessage = "Deleted “\(snapshot.label)”."
        } else {
            statusMessage = "That snapshot couldn’t be deleted."
        }
    }

    private func exportArchive(_ snapshot: TimeCapsuleSnapshot) {
        Task {
            let tracks = await ArchiveTrackInputResolver.resolve(
                snapshot: snapshot, store: store, infos: infos)
            archiveExportSubject = .timeCapsule(
                snapshot: snapshot,
                tracks: tracks)
            isShowingArchiveExport = true
        }
    }
}
