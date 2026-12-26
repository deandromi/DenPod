// DenPod companion — shared Discover UI primitives.
//
// One visual language for every Discover room: a serif title, a quiet
// sans-serif machine line, hairline-delimited blocks and glass actions. The
// components here remove the repeated section chrome from the individual
// rooms so a layout tweak lands everywhere at once.

import SwiftUI
import DenPodCompanion

// MARK: - Layout

/// The museum heading at the top of a Discover room or studio tool.
struct DiscoverIntro: View {
    let title: String
    let subtitle: String

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(title)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(subtitle)
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 18)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }
}

/// A quiet content block: 28 pt side margins, generous vertical rhythm and one
/// hairline under the block rather than between its rows.
struct DiscoverBlock<Content: View>: View {
    let spacing: CGFloat
    private let content: () -> Content

    init(spacing: CGFloat = 12, @ViewBuilder content: @escaping () -> Content) {
        self.spacing = spacing
        self.content = content
    }

    var body: some View {
        VStack(alignment: .leading, spacing: spacing) {
            content()
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }
}

/// A block heading with optional subtitle and trailing count or actions.
struct DiscoverBlockHeader<Trailing: View>: View {
    let title: String
    let subtitle: String?
    let trailing: Trailing

    init(title: String, subtitle: String? = nil,
         @ViewBuilder trailing: () -> Trailing) {
        self.title = title
        self.subtitle = subtitle
        self.trailing = trailing()
    }

    init(title: String, subtitle: String? = nil) where Trailing == EmptyView {
        self.title = title
        self.subtitle = subtitle
        self.trailing = EmptyView()
    }

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            VStack(alignment: .leading, spacing: 3) {
                Text(title)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                if let subtitle {
                    Text(subtitle)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
            Spacer(minLength: 12)
            trailing
        }
    }
}

/// A selected row uses §5.4's selection mark, never a background block.
struct DiscoverSelectableRow<Content: View>: View {
    let isSelected: Bool
    let accent: Color
    let action: () -> Void
    private let content: () -> Content

    init(isSelected: Bool, accent: Color, action: @escaping () -> Void,
         @ViewBuilder content: @escaping () -> Content) {
        self.isSelected = isSelected
        self.accent = accent
        self.action = action
        self.content = content
    }

    var body: some View {
        Button(action: action) {
            content()
                .frame(maxWidth: .infinity, alignment: .leading)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .denPodSelectionMark(isSelected: isSelected, accent: accent)
    }
}

// MARK: - Text and fields

struct DiscoverMetaText: View {
    let text: String

    init(_ text: String) {
        self.text = text
    }

    var body: some View {
        Text(text)
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
            .monospacedDigit()
            .fixedSize(horizontal: false, vertical: true)
    }
}

struct DiscoverStatusNote: View {
    let message: String?
    var color: Color = DenPodTheme.muted

    init(message: String?, color: Color = DenPodTheme.muted) {
        self.message = message
        self.color = color
    }

    @ViewBuilder
    var body: some View {
        if let message, !message.isEmpty {
            Text(message)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(color)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

struct DiscoverField<Content: View>: View {
    let label: String
    private let content: () -> Content

    init(_ label: String, @ViewBuilder content: @escaping () -> Content) {
        self.label = label
        self.content = content
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            content()
        }
    }
}

struct DiscoverTextArea: View {
    let placeholder: String
    @Binding var text: String

    var body: some View {
        TextField(placeholder, text: $text, axis: .vertical)
            .textFieldStyle(.plain)
            .font(DenPodTheme.bodySerifFont)
            .foregroundStyle(DenPodTheme.ink)
            .lineLimit(5...12)
            .padding(10)
            .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
            .overlay {
                RoundedRectangle(cornerRadius: 8)
                    .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
            }
    }
}

struct DiscoverSearchField: View {
    let placeholder: String
    @Binding var text: String

    var body: some View {
        HStack(spacing: 6) {
            Image(systemName: "magnifyingglass")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)
            TextField(placeholder, text: $text)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .accessibilityLabel(placeholder)
        }
        .padding(.horizontal, 9)
        .padding(.vertical, 6)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 7))
        .overlay {
            RoundedRectangle(cornerRadius: 7)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }
}

// MARK: - Pickers

/// The segmented tab bar used by the Discover sub-rooms.
struct DiscoverModeBar<Option: Hashable & Identifiable>: View {
    let accessibilityLabel: String
    @Binding var selection: Option
    let options: [Option]
    let title: (Option) -> String
    var maxWidth: CGFloat = 360

    var body: some View {
        Picker(accessibilityLabel, selection: $selection) {
            ForEach(options) { option in
                Text(title(option)).tag(option)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .accessibilityLabel(accessibilityLabel)
        .frame(maxWidth: maxWidth, alignment: .leading)
        .padding(.horizontal, 28)
        .padding(.vertical, 10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.canvas)
        .denPodBlockHairline()
    }
}

/// A keyboard-friendly library track picker. Long libraries get an inline
/// filter field so a track can be found without scrolling a long menu.
struct DiscoverTrackPicker: View {
    let label: String
    var placeholder: String = "Choose a track"
    @Binding var selection: ContentHash?
    let tracks: [DiscoverTrackInfo]
    var includeDuration: Bool = false
    var maxWidth: CGFloat = 460
    var filterable: Bool = false

    @State private var query = ""

    private var showsFilter: Bool { filterable && tracks.count > 8 }

    private var visibleTracks: [DiscoverTrackInfo] {
        let trimmed = query.trimmingCharacters(in: .whitespacesAndNewlines)
        guard showsFilter, !trimmed.isEmpty else { return tracks }
        return tracks.filter { info in
            info.track.contentHash == selection
                || info.displayTitle.localizedCaseInsensitiveContains(trimmed)
                || info.artist.localizedCaseInsensitiveContains(trimmed)
                || info.album.localizedCaseInsensitiveContains(trimmed)
        }
    }

    var body: some View {
        DiscoverField(label) {
            if showsFilter {
                HStack(spacing: 8) {
                    DiscoverSearchField(placeholder: "Filter \(label.lowercased())",
                                        text: $query)
                        .frame(width: 170)
                    picker
                        .frame(maxWidth: max(220, maxWidth - 178),
                               alignment: .leading)
                }
                if !query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
                   visibleTracks.count <= 1 {
                    DiscoverStatusNote(message: "No tracks match this filter.")
                }
            } else {
                picker.frame(maxWidth: maxWidth, alignment: .leading)
            }
        }
    }

    private var picker: some View {
        Picker(label, selection: $selection) {
            Text(placeholder)
                .tag(Optional<ContentHash>.none)
            ForEach(visibleTracks, id: \.track.contentHash) { info in
                Text(info.pickerLabel(includeDuration: includeDuration))
                    .tag(Optional(info.track.contentHash))
            }
        }
        .labelsHidden()
        .pickerStyle(.menu)
        .accessibilityLabel(label)
    }
}

extension DiscoverTrackInfo {
    /// The canonical one-line label for track menus across Discover.
    func pickerLabel(includeDuration: Bool = false) -> String {
        let trimmedArtist = artist.trimmingCharacters(in: .whitespacesAndNewlines)
        let base = trimmedArtist.isEmpty
            ? displayTitle : "\(displayTitle) — \(trimmedArtist)"
        guard includeDuration, durationMS > 0 else { return base }
        return "\(base) · \(durationLabel)"
    }
}

// MARK: - Actions, badges and feedback

struct DiscoverActionButton: View {
    let title: String
    var busyTitle: String? = nil
    var systemImage: String? = nil
    var isBusy: Bool = false
    var small: Bool = false
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            HStack(spacing: 6) {
                if isBusy {
                    ProgressView().controlSize(.small)
                } else if let systemImage {
                    Image(systemName: systemImage)
                        .accessibilityHidden(true)
                }
                Text(isBusy ? (busyTitle ?? title) : title)
                    .font(DenPodTheme.infoFont)
            }
        }
        .buttonStyle(.glass)
        .controlSize(small ? .small : .regular)
    }
}

/// Action row plus inline feedback, so a button and its result stay together.
struct DiscoverActionFooter<Content: View>: View {
    let note: String?
    private let content: () -> Content

    init(note: String? = nil, @ViewBuilder content: @escaping () -> Content) {
        self.note = note
        self.content = content
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 10) {
                content()
            }
            DiscoverStatusNote(message: note)
        }
    }
}

struct DiscoverBadge: View {
    let text: String
    var accent: Color

    var body: some View {
        Text(text)
            .font(DenPodTheme.metaFont)
            .foregroundStyle(accent)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(accent.opacity(0.12), in: Capsule())
    }
}

struct DiscoverMetricBadge: View {
    let label: String
    let value: String
    var accent: Color? = nil

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(accent ?? DenPodTheme.ink)
                .monospacedDigit()
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .stroke(DenPodTheme.hairline.opacity(0.55), lineWidth: 1)
        }
    }
}

struct DiscoverEmptyState: View {
    let title: String
    let message: String

    var body: some View {
        VStack(alignment: .leading, spacing: 5) {
            Text(title)
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            Text(message)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

// MARK: - Meters and tab layers

struct DiscoverMeter: View {
    let seconds: Int
    let limit: Int
    let accent: Color
    var label: String = "Duration"

    private var isOver: Bool { seconds > limit }

    var body: some View {
        GeometryReader { proxy in
            meterBody(width: proxy.size.width)
        }
        .frame(height: 5)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(label)
        .accessibilityValue(
            "\(DiscoverFormat.clock(seconds: seconds)) of \(DiscoverFormat.clock(seconds: limit))"
        )
    }

    private func meterBody(width: CGFloat) -> some View {
        let fraction: CGFloat
        if limit > 0 {
            fraction = min(1.0, max(0.0, CGFloat(seconds) / CGFloat(limit)))
        } else {
            fraction = 0
        }
        return ZStack(alignment: .leading) {
            RoundedRectangle(cornerRadius: 2.5)
                .fill(DenPodTheme.hairline.opacity(0.45))
            RoundedRectangle(cornerRadius: 2.5)
                .fill(isOver ? DenPodTheme.roomEmpty : accent)
                .frame(width: width * fraction)
        }
    }
}

extension View {
    /// Keep every tab's state alive while only the active room draws and
    /// receives hit testing.
    func discoverTabLayer(active: Bool) -> some View {
        self
            .opacity(active ? 1 : 0)
            .allowsHitTesting(active)
            .accessibilityHidden(!active)
    }
}
