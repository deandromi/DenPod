// DenPod companion — one library row and the three museum densities.
//
// No cards, rounded corners or shadows touch the content. Selection is the
// accent title and a 3 pt mark at the leading edge; a cover tile is a square
// print with no shadow even on hover.

import SwiftUI
import DenPodCompanion

struct LibraryRow: Identifiable {
    let id: String
    let selection: LibrarySelection
    let title: String
    let subtitle: String?
    let formatLine: String?
    let isUnsorted: Bool
    let sortOrder: DenPodCompanion.SortOrder
    let coverTrack: Track?
    let trackCount: Int
    let totalBytes: UInt64
    let artistSortKey: String
    let albumSortKey: String
}

struct LibraryRowView: View {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var hovering = false
    @Environment(CompanionStore.self) private var store

    let row: LibraryRow
    let density: LibraryDensity
    let accent: Color
    let showFormat: Bool
    let isSelected: Bool
    let onOpen: () -> Void
    let onRemove: () -> Void

    var body: some View {
        Group {
            if density == .covers {
                button
            } else {
                button
                    .denPodSelectionMark(isSelected: isSelected, accent: accent)
            }
        }
    }

    private var button: some View {
        Button(action: onOpen) {
            content
                .contentShape(Rectangle())
        }
        .buttonStyle(DenPodPress(cover: density == .covers))
        .onHover { inside in
            if density == .covers { hovering = inside }
        }
        .contextMenu {
            Button("Open Details", action: onOpen)
            Divider()
            Button(removalLabel, role: .destructive, action: onRemove)
            if isScheduledForRemoval {
                Button("Cancel Pending Removals") {
                    store.cancelPendingDeviceRemovals()
                }
            }
        }
    }

    private var removalLabel: String {
        DenPodLibraryPresentation.removalLabel(for: row.selection) {
            store.isStaged($0)
        }
    }

    private var isScheduledForRemoval: Bool {
        let pending = store.pendingDeviceRemovalPaths
        guard !pending.isEmpty else { return false }
        return row.selection.tracks.contains {
            DenPodLibraryPresentation.isRemovalScheduled($0, pendingPaths: pending)
        }
    }

    @ViewBuilder
    private var content: some View {
        switch density {
        case .compact:
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                titleText()
                if let subtitle = row.subtitle, !subtitle.isEmpty {
                    Text(subtitle)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
                Spacer(minLength: 16)
                if showFormat, let format = row.formatLine {
                    Text(format)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 7)
            .frame(maxWidth: .infinity, alignment: .leading)

        case .standard:
            HStack(spacing: 12) {
                LibraryCoverView(track: row.coverTrack, size: 32)

                VStack(alignment: .leading, spacing: 2) {
                    titleText()
                    if let subtitle = row.subtitle, !subtitle.isEmpty {
                        Text(subtitle)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                }

                Spacer(minLength: 16)

                if showFormat, let format = row.formatLine {
                    Text(format)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 6)
            .frame(maxWidth: .infinity, alignment: .leading)

        case .covers:
            VStack(alignment: .leading, spacing: 8) {
                LibraryCoverView(track: row.coverTrack, size: 150)
                    .offset(y: hovering && !reduceMotion ? -4 : 0)
                    .denPodChange(on: hovering)

                VStack(alignment: .leading, spacing: 2) {
                    titleText(lineLimit: 2)
                    if let subtitle = row.subtitle, !subtitle.isEmpty {
                        Text(subtitle)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                    if showFormat, let format = row.formatLine {
                        Text(format)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                }
                .denPodSelectionMark(isSelected: isSelected, accent: accent)
            }
            .frame(width: 150, alignment: .leading)
        }
    }

    private func titleText(lineLimit: Int = 1) -> some View {
        Text(row.title)
            .font(DenPodTheme.nameFont)
            .foregroundStyle(isSelected ? accent : DenPodTheme.ink)
            .lineLimit(lineLimit)
    }
}
