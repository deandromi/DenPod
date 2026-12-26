// DenPod companion — the list and cover-wall layouts.
//
// The rows are the same museum rows at every density; a lyric match appends
// one quiet line beneath the row without turning it into a card.

import SwiftUI
import DenPodCompanion

struct LibraryListView: View {
    let rows: [LibraryRow]
    let density: LibraryDensity
    let showFormat: Bool
    let accent: Color
    let isSelected: (LibraryRow) -> Bool
    let lyricSnippet: (LibraryRow) -> String?
    let onOpen: (LibraryRow) -> Void
    let onRemove: (LibraryRow) -> Void

    var body: some View {
        switch density {
        case .compact, .standard:
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 0) {
                    ForEach(rows) { row in
                        rowWithLyricSnippet(row)
                    }
                }
                .padding(.top, 8)
                .padding(.bottom, 24)
            }

        case .covers:
            ScrollView {
                LazyVGrid(
                    columns: [GridItem(.adaptive(minimum: 168), spacing: 24, alignment: .leading)],
                    alignment: .leading,
                    spacing: 28
                ) {
                    ForEach(rows) { row in
                        rowWithLyricSnippet(row)
                    }
                }
                .padding(.horizontal, 28)
                .padding(.top, 20)
                .padding(.bottom, 28)
            }
        }
    }

    @ViewBuilder
    private func rowWithLyricSnippet(_ row: LibraryRow) -> some View {
        let snippet = lyricSnippet(row)
        VStack(alignment: .leading, spacing: 0) {
            LibraryRowView(
                row: row,
                density: density,
                accent: accent,
                showFormat: showFormat,
                isSelected: isSelected(row),
                onOpen: { onOpen(row) },
                onRemove: { onRemove(row) }
            )
            if let snippet {
                Text(snippet)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
                    .padding(.horizontal, 28)
                    .padding(.bottom, 4)
            }
        }
    }
}
