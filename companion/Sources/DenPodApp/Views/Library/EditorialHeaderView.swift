// DenPod companion — the editorial detail header and track list.
//
// §5.1: the cover is the only saturated colour, the ground stays white, and
// nothing is drawn as a card. The hairline closes the block.

import SwiftUI
import DenPodCompanion

struct EditorialHeaderView: View {
    @Environment(CompanionStore.self) private var store
    let model: EditorialDetailModel

    @State private var tagEditorModel: TagEditorSheetModel?

    var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            LibraryCoverView(track: model.selection.primaryTrack, size: 220)

            VStack(alignment: .leading, spacing: 8) {
                Text(model.selection.kindLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                Text(model.displayTitle)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)

                if model.isUnsorted {
                    Text("Files with no metadata")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)

                    if model.displayTitle != unsortedFolder {
                        Text(unsortedFolder)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                } else {
                    if let artist = model.displayArtist, !artist.isEmpty {
                        Text(artist)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)
                    }

                    if let album = model.displayAlbum, !album.isEmpty,
                       album != model.displayTitle {
                        Text(album)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }

                if let formatLine = model.formatLine(showFormat: store.showFormatAndBitrate) {
                    Text(formatLine)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                if let countLine = model.countLine {
                    Text(countLine)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                HStack(spacing: 12) {
                    Button(removalLabel) {
                        model.removeSelection(store: store)
                    }
                    .buttonStyle(.plain)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                    if canEditTags {
                        Button("Edit Tags & Cover") {
                            openTagEditor()
                        }
                        .buttonStyle(.plain)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.ink)
                    } else if showsDeviceOnlyEditNote {
                        Text("Only local staged Mac files can be edited — re-add from your Mac to edit tags and sync.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .fixedSize(horizontal: false, vertical: true)
                    }

                    if hasScheduledRemoval {
                        Text("Removal scheduled for next sync")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.roomEmpty)

                        Button("Cancel Pending Removals") {
                            store.cancelPendingDeviceRemovals()
                        }
                        .buttonStyle(.glass)
                        .controlSize(.small)
                    }
                }
                .padding(.top, 4)
            }
        }
        .padding(.horizontal, 32)
        .padding(.top, 32)
        .padding(.bottom, 26)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
        .sheet(item: $tagEditorModel) { sheetModel in
            TagEditorSheet(model: sheetModel)
        }
    }

    private var removalLabel: String {
        DenPodLibraryPresentation.removalLabel(for: model.selection) {
            store.isStaged($0)
        }
    }

    private var hasScheduledRemoval: Bool {
        let pending = store.pendingDeviceRemovalPaths
        guard !pending.isEmpty else { return false }
        return model.selection.tracks.contains {
            DenPodLibraryPresentation.isRemovalScheduled($0, pendingPaths: pending)
        }
    }

    // MARK: - Tag editing

    /// Whether the primary track has a local staged Mac file that can be
    /// edited. Device-only tracks (no local staged source URL) are never
    /// editable — the editor must never silently fall back to writing through
    /// the mounted iPod volume (H6).
    private var canEditTags: Bool {
        guard !store.isSyncing, !store.isSyncStarting else { return false }
        guard let track = model.selection.primaryTrack else { return false }
        guard let source = store.sourceURL(for: track.contentHash) else { return false }
        return FileManager.default.fileExists(atPath: source.path)
    }

    /// Whether to show the calm "device-only" note beside the disabled edit
    /// action: the selection has a primary track, it is not locally staged,
    /// and no sync is in flight (during a sync the button is simply hidden).
    private var showsDeviceOnlyEditNote: Bool {
        guard !store.isSyncing, !store.isSyncStarting else { return false }
        guard let track = model.selection.primaryTrack else { return false }
        return store.sourceURL(for: track.contentHash) == nil
    }

    /// Resolve the primary track's local staged file and any batch tracks,
    /// then present the sheet. Only local staged Mac files are resolved —
    /// `deviceRoot` is never consulted, so a mounted iPod is never edited
    /// in place (H6). For an album or artist selection the remaining tracks
    /// are passed as a batch so one save updates the whole group.
    private func openTagEditor() {
        guard !store.isSyncing, !store.isSyncStarting else { return }
        guard let primary = model.selection.primaryTrack else { return }
        guard let source = store.sourceURL(for: primary.contentHash),
              FileManager.default.fileExists(atPath: source.path) else { return }
        let fileURL = source

        let others = model.selection.tracks.filter { $0.contentHash != primary.contentHash }
        var batchURLs: [ContentHash: URL] = [:]
        var editableOthers: [Track] = []
        for track in others {
            guard let trackSource = store.sourceURL(for: track.contentHash),
                  FileManager.default.fileExists(atPath: trackSource.path) else { continue }
            batchURLs[track.contentHash] = trackSource
            editableOthers.append(track)
        }

        // Collect every file URL that will be written so the store can
        // re-hash and re-stage them after the save (H4 + H5).
        var editedURLs = [fileURL]
        editedURLs.append(contentsOf: batchURLs.values)

        tagEditorModel = TagEditorSheetModel(
            track: primary,
            fileURL: fileURL,
            batchTracks: editableOthers,
            batchFileURLs: batchURLs,
            onSaved: {
                Task {
                    await store.refreshEditedTracks(urls: editedURLs)
                    await model.load(store: store)
                }
            })
    }
}

struct EditorialTrackListView: View {
    @Environment(CompanionStore.self) private var store
    let model: EditorialDetailModel

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Text("Tracks")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)
                .padding(.bottom, 10)

            ForEach(model.selection.tracks, id: \.contentHash) { track in
                trackRow(track)
            }
        }
        .padding(.horizontal, 32)
        .padding(.vertical, 22)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func trackRow(_ track: Track) -> some View {
        let facts = model.loadedFacts[track.contentHash]
        let metadata = facts?.metadata

        return HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(metadata?.title ?? denPodDisplayFilename(track))
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)

            if model.selection.isArtist, let album = metadata?.album, !album.isEmpty {
                Text(album)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }

            Spacer(minLength: 16)

            if store.showFormatAndBitrate, let facts {
                Text(denPodFormatLine(for: track, bitrateKbps: facts.bitrateKbps))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }
        }
        .padding(.vertical, 6)
    }
}
