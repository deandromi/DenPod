// DenPod companion — the shared editorial chrome for Updates & Repair.
//
// §5.4's museum rules: a block is a serif heading over generously spaced
// content with one pixel hairline beneath it — never a rounded surface card,
// never a divider between rows. Status is a calm dot and tabular meta text,
// never capsule chrome inside content.

import SwiftUI
import UniformTypeIdentifiers

enum UpdatesChrome {

    /// Open-panel types for `extensions`. An extension with no declared
    /// UTI (`.ipod`, `.denpod`) maps to nil, which would silently make it
    /// unpickable; the generic data type keeps it selectable and the
    /// helper's own extension validation remains the refusal.
    static func imageContentTypes(forExtensions extensions: [String]) -> [UTType] {
        var types = extensions.compactMap { UTType(filenameExtension: $0) }
        if types.count < extensions.count {
            types.append(.data)
        }
        return types
    }

    /// A flat museum section: serif heading, generous spacing, and a single
    /// hairline beneath the whole block. No background, no rounded card.
    @MainActor
    static func settingsGroup<Content: View>(
        _ title: String,
        @ViewBuilder content: () -> Content
    ) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text(title)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 14) {
                content()
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .padding(.bottom, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    static func infoRow(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 16) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 96, alignment: .leading)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .textSelection(.enabled)
        }
    }

    /// A calm status mark: a small colour dot and tabular meta text. No
    /// capsule, no fill, no stroke.
    static func pill(_ text: String, color: Color) -> some View {
        HStack(spacing: 6) {
            Circle()
                .fill(color)
                .frame(width: 6, height: 6)
                .accessibilityHidden(true)
            Text(text)
                .font(DenPodTheme.metaFont.monospacedDigit())
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)
        }
        .accessibilityElement(children: .combine)
    }

    static func helperText(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
            .fixedSize(horizontal: false, vertical: true)
    }

    /// Collapsed technical detail: full paths, hashes and tool output live
    /// here, never inline in the calm path.
    static func technicalDetails<Content: View>(
        _ title: String = "Technical details",
        @ViewBuilder content: @escaping () -> Content
    ) -> some View {
        DisclosureGroup(title) {
            VStack(alignment: .leading, spacing: 6) {
                content()
            }
            .padding(.top, 8)
        }
        .font(DenPodTheme.metaFont)
        .foregroundStyle(DenPodTheme.muted)
    }

    static func monoLine(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
            .textSelection(.enabled)
            .fixedSize(horizontal: false, vertical: true)
    }
}
