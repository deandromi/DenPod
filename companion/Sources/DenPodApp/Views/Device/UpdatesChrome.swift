// DenPod companion — the shared card chrome for Updates & Repair.
//
// DeviceSettingsView's `settingsGroup` recipe, factored so the four cards
// on this page draw exactly that card: a `headingFont` title outside, the
// content padded 18 on `surface` in a 16 pt rounded rectangle stroked with
// the hairline. Rows are 96 pt labels; dividers are the hairline.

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

    static func settingsGroup<Content: View>(
        _ title: String,
        @ViewBuilder content: () -> Content
    ) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            Text(title)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 14) {
                content()
            }
            .padding(18)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 16))
            .overlay {
                RoundedRectangle(cornerRadius: 16)
                    .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
            }
        }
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

    static func divider() -> some View {
        Divider().background(DenPodTheme.hairline)
    }

    /// A small status pill: a coloured dot and one concise line.
    static func pill(_ text: String, color: Color) -> some View {
        HStack(spacing: 6) {
            Circle()
                .fill(color)
                .frame(width: 7, height: 7)
            Text(text)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 5)
        .background(DenPodTheme.canvas, in: Capsule())
        .overlay {
            Capsule().stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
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
            .font(.system(size: 11.5, design: .monospaced))
            .foregroundStyle(DenPodTheme.muted)
            .textSelection(.enabled)
            .fixedSize(horizontal: false, vertical: true)
    }
}
