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

    /// Whether the primary track's file is reachable for tag editing.
    private var canEditTags: Bool {
        guard let track = model.selection.primaryTrack else { return false }
        let root = store.monitor.connectedDevice?.mountURL
        let source = store.sourceURL(for: track.contentHash)
        return LibraryMedia.fileURL(for: track, deviceRoot: root, sourceURL: source) != nil
    }

    /// Resolve the primary track's file and any batch tracks, then present the
    /// sheet. For an album or artist selection the remaining tracks are passed
    /// as a batch so one save updates the whole group.
    private func openTagEditor() {
        guard let primary = model.selection.primaryTrack else { return }
        let root = store.monitor.connectedDevice?.mountURL
        let source = store.sourceURL(for: primary.contentHash)
        guard let fileURL = LibraryMedia.fileURL(for: primary, deviceRoot: root,
                                                  sourceURL: source) else { return }

        let others = model.selection.tracks.filter { $0.contentHash != primary.contentHash }
        var batchURLs: [ContentHash: URL] = [:]
        for track in others {
            let trackSource = store.sourceURL(for: track.contentHash)
            if let url = LibraryMedia.fileURL(for: track, deviceRoot: root,
                                              sourceURL: trackSource) {
                batchURLs[track.contentHash] = url
            }
        }

        tagEditorModel = TagEditorSheetModel(
            track: primary,
            fileURL: fileURL,
            batchTracks: others,
            batchFileURLs: batchURLs,
            onSaved: {
                Task { await model.load(store: store) }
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
