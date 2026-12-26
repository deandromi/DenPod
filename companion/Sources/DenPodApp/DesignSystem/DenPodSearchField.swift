// DenPod companion — §5's flat search field.
//
// One line of text, a quiet magnifier and a single bottom hairline. No filled
// box, no rounded rectangle, no card: the field sits on the museum wall like
// the rows do. The clear button only appears once there is text, and the
// optional focus binding lets ⌘F land the caret here from anywhere.

import SwiftUI

struct DenPodSearchField: View {
    let placeholder: String
    @Binding var text: String
    let focus: FocusState<Bool>.Binding?

    @Environment(\.displayScale) private var displayScale

    init(_ placeholder: String,
         text: Binding<String>,
         focus: FocusState<Bool>.Binding? = nil) {
        self.placeholder = placeholder
        self._text = text
        self.focus = focus
    }

    var body: some View {
        HStack(spacing: 8) {
            Image(systemName: "magnifyingglass")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)

            field

            if !text.isEmpty {
                Button {
                    text = ""
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .foregroundStyle(DenPodTheme.muted)
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Clear search")
                .help("Clear search")
            }
        }
        .padding(.vertical, 7)
        .frame(maxWidth: .infinity, alignment: .leading)
        .overlay(alignment: .bottom) {
            Rectangle()
                .fill(DenPodTheme.hairline)
                .frame(height: 1 / max(displayScale, 1))
                .accessibilityHidden(true)
        }
    }

    @ViewBuilder
    private var field: some View {
        if let focus {
            TextField(placeholder, text: $text)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .focused(focus)
                .accessibilityLabel(placeholder)
        } else {
            TextField(placeholder, text: $text)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .accessibilityLabel(placeholder)
        }
    }
}
