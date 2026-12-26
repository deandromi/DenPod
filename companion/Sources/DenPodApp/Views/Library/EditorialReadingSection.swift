// DenPod companion — the editorial reading section.
//
// §5.7 reserved the body style for credits, release notes and biography; the
// space stays empty until a person asks for it (§7.4). Cover art and lyrics
// lookups sit beside it, each stating what happened.

import SwiftUI
import DenPodCompanion

struct EditorialReadingSection: View {
    @Environment(CompanionStore.self) private var store
    let model: EditorialDetailModel

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Editorial")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Credits, release notes and biography.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            editorialBody

            HStack(spacing: 10) {
                Button {
                    model.fetchEditorialNotes(store: store)
                } label: {
                    Text(model.editorialState == .fetching ? "Fetching…" : "Look Up Metadata")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(model.editorialState == .fetching)

                Button {
                    model.fetchCoverArt(store: store)
                } label: {
                    Text(model.isFetchingCover ? "Fetching Cover…" : "Fetch Cover Art")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(model.isFetchingCover || model.selection.isUnsortedPlace)

                Button {
                    model.fetchLyrics(store: store)
                } label: {
                    HStack(spacing: 6) {
                        if store.isFetchingLyrics {
                            ProgressView()
                                .controlSize(.small)
                        }
                        Text(store.isFetchingLyrics ? "Fetching Lyrics…" : "Fetch Lyrics")
                            .font(DenPodTheme.infoFont)
                    }
                }
                .buttonStyle(.glass)
                .disabled(store.isFetchingLyrics || model.selection.tracks.isEmpty)
                .help("Look up timed lyrics for this selection")
            }

            if let message = model.coverStatusMessage {
                Text(message)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let message = model.lyricsStatusMessage {
                Text(message)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 32)
        .padding(.vertical, 26)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    @ViewBuilder
    private var editorialBody: some View {
        switch model.editorialState {
        case .reserved:
            Text("This space is reserved. Fetch editorial notes to fill it; nothing is fetched automatically.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)

        case .fetching:
            Text("Looking for editorial notes…")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)

        case .loaded(let text):
            VStack(alignment: .leading, spacing: 8) {
                Text(text)
                    .font(DenPodTheme.bodySerifFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineSpacing(4)
                    .lineLimit(model.isEditorialExpanded ? nil : 12)
                    .denPodChange(on: model.isEditorialExpanded)

                if !model.isEditorialExpanded {
                    Button("Show More") {
                        model.isEditorialExpanded = true
                    }
                    .buttonStyle(.plain)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                }
            }

        case .unavailable(let reason):
            Text(reason)
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }
}
