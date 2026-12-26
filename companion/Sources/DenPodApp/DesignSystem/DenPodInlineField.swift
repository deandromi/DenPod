// DenPod companion — §5's flat inline field.
//
// The library and editorial panes need a quiet input that reads as a line on
// paper rather than a boxed control. It replaces `.roundedBorder` and the
// Discover-only field helper so `Views/Library/` no longer depends upward on
// `Views/Discover/`.

import SwiftUI

struct DenPodInlineField: View {
    let placeholder: String
    @Binding var text: String
    let axis: Axis
    let lineLimit: ClosedRange<Int>?
    let font: Font

    @Environment(\.displayScale) private var displayScale

    init(_ placeholder: String,
         text: Binding<String>,
         axis: Axis = .horizontal,
         lineLimit: ClosedRange<Int>? = nil,
         font: Font = DenPodTheme.infoFont) {
        self.placeholder = placeholder
        self._text = text
        self.axis = axis
        self.lineLimit = lineLimit
        self.font = font
    }

    var body: some View {
        field
            .textFieldStyle(.plain)
            .font(font)
            .foregroundStyle(DenPodTheme.ink)
            .padding(.vertical, 6)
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
        if let lineLimit {
            TextField(placeholder, text: $text, axis: axis)
                .lineLimit(lineLimit)
        } else {
            TextField(placeholder, text: $text, axis: axis)
        }
    }
}
