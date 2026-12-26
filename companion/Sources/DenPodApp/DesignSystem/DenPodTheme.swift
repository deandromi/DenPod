// DenPod companion — §5.6's colour, §5.2 and §7.2's two families, §5.4's marks.
//
// The device's palette is a set of roles, not a set of hex values; this file is
// the Mac's copy of that table. The values are §5.6's, and the five accents are
// the set the owner asked to keep available as a setting. `hex` is the spelling
// the settings table shows; `color` is the same value for SwiftUI.
//
// The Mac's type ladder is the platform's, not the 320x240 device's (§7.2). The
// families stay — Playfair for the music, IBM Plex Sans for the machine — but
// the sizes are ones a display reads at arm's length. There are no light
// weights and no uppercase letter-spaced micro-labels: both are device habits
// that read as a dashboard in a Mac app.
//
// A family is used when it is installed or has been registered from the app
// bundle; otherwise the system's serif or sans is the fallback, so the design
// system draws before the licensed files are in place. The app registers the
// bundled families at launch; the fallbacks are deliberately quiet.
//
// §5.4's two marks are modifiers rather than colours: a selection is a 3 pt
// accent bar at the leading edge plus an accent title, never a background
// block, and a hairline belongs under a block, never between its rows.

import AppKit
import SwiftUI

/// §5.6's five accents, in the document's order.
///
/// The raw value is the identifier the settings and tests use (`terracotta`);
/// `hex` is the value from the document's table (`#B4552A`). Keeping the two
/// separate is what lets a person change the setting without the stored value
/// becoming a colour literal.
public enum DenPodAccent: String, CaseIterable, Identifiable, Sendable {
    case terracotta
    case blue
    case green
    case red
    case indigo

    public var id: String { rawValue }

    /// The document's value, with the leading `#`.
    public var hex: String {
        switch self {
        case .terracotta: return "#B4552A"
        case .blue: return "#2E6FC6"
        case .green: return "#3E8E4E"
        case .red: return "#C63A2E"
        case .indigo: return "#4A41FF"
        }
    }

    /// The name a person sees in the setting.
    public var displayName: String {
        switch self {
        case .terracotta: return "Terracotta"
        case .blue: return "Blue"
        case .green: return "Green"
        case .red: return "Red"
        case .indigo: return "Indigo"
        }
    }

    /// The accent as SwiftUI draws it. It is read back from `hex`, so the
    /// document's table has one spelling rather than two that can drift.
    public var color: Color {
        let value = UInt32(hex.dropFirst(), radix: 16) ?? 0
        return Color(hex: value)
    }
}

/// §5.6's roles, §5.2's families and §5.4's marks, in one table.
public enum DenPodTheme {

    // MARK: - macOS 26 adaptive colour roles

    /// Adaptive window ground that follows Light and Dark appearances.
    public static let ground = Color(nsColor: .windowBackgroundColor)

    /// Primary canvas backdrop for detail panes.
    public static let canvas = Color(nsColor: .windowBackgroundColor)

    /// Elevated control surface for grouped settings and cards.
    public static let surface = Color(nsColor: .controlBackgroundColor)

    /// Primary label colour.
    public static let ink = Color.primary

    /// Secondary metadata label colour.
    public static let muted = Color.secondary

    /// Subtle structural divider.
    public static let hairline = Color(nsColor: .separatorColor)

    /// Crisp white doorway and vinyl label cutout behind room tints.
    public static let roomCutout = Color.white

    /// §5.3's empty room.
    public static let roomEmpty = Color(hex: 0xC63A2E)

    /// §5.3's error room.
    public static let roomError = Color(hex: 0x2E6FC6)

    /// §5.3's syncing and charging room.
    public static let roomSync = Color(hex: 0x3E8E4E)

    // MARK: - §5.2 and §7.2: two families, one division of labour

    /// The screen's title, in Playfair when available.
    static var welcomeFont: Font { playfair(54, weight: .bold) }
    static var introductionFont: Font { plexSans(17, weight: .regular) }
    public static var displayFont: Font { playfair(28, weight: .bold) }

    /// A section heading; regular is allowed, semibold gives it a Mac weight.
    public static var headingFont: Font { playfair(20, weight: .semibold) }

    /// An album, artist or track name.
    public static var nameFont: Font { playfair(16, weight: .regular) }

    /// Times, counts, lengths, labels — the machine's voice.
    public static var infoFont: Font { plexSans(13, weight: .regular) }

    /// The smallest line, and the one that stays muted.
    public static var metaFont: Font { plexSans(11.5, weight: .medium) }

    /// §5.7's reserved editorial style, at the Mac's size rather than 12 px.
    public static var bodySerifFont: Font { playfair(14, weight: .regular) }

    // MARK: - Font resolution

    private static func playfair(_ size: CGFloat, weight: Font.Weight) -> Font {
        let names: [String]
        if weight == .bold {
            names = [
                "PlayfairDisplay-Bold", "PlayfairDisplay-Black",
                "Playfair-Bold", "Playfair-Black"
            ]
        } else if weight == .semibold {
            names = [
                "PlayfairDisplay-SemiBold", "PlayfairDisplay-Medium",
                "Playfair-SemiBold", "Playfair-Medium"
            ]
        } else {
            names = ["PlayfairDisplay-Regular", "Playfair-Regular"]
        }
        return font(names: names, families: ["Playfair Display", "Playfair"],
                    size: size, weight: weight, design: .serif)
    }

    private static func plexSans(_ size: CGFloat, weight: Font.Weight) -> Font {
        let names = weight == .medium
            ? ["IBMPlexSans-Medium", "IBMPlexSans-SemiBold"]
            : ["IBMPlexSans-Regular", "IBMPlexSans"]
        return font(names: names, families: ["IBM Plex Sans"],
                    size: size, weight: weight, design: .default)
    }

    /// A specific instance when the family is registered, the family with a
    /// weight when only the variable face is present, and the system's own
    /// serif or sans when neither is. `NSFont` is asked rather than guessed, so
    /// a missing licence file cannot silently produce the wrong design.
    private static func font(names: [String], families: [String], size: CGFloat,
                             weight: Font.Weight, design: Font.Design) -> Font {
        for name in names where NSFont(name: name, size: size) != nil {
            return .custom(name, size: size)
        }
        for family in families where NSFont(name: family, size: size) != nil {
            return .custom(family, size: size).weight(weight)
        }
        return .system(size: size, weight: weight, design: design)
    }
}

// MARK: - §5.6: a packed colour

public extension Color {
    /// A colour from a packed 24-bit `0xRRGGBB` value, in sRGB.
    ///
    /// The document states its values as hex, so the table above should be
    /// readable as the document. This is the one conversion, and it is exact:
    /// each channel is an integer 0...255 divided by 255, not a rounded 8-bit
    /// approximation of a percentage.
    init(hex: UInt32) {
        let red = Double((hex >> 16) & 0xFF) / 255.0
        let green = Double((hex >> 8) & 0xFF) / 255.0
        let blue = Double(hex & 0xFF) / 255.0
        self.init(.sRGB, red: red, green: green, blue: blue, opacity: 1.0)
    }
}

// MARK: - §5.4: the selection is a mark, not a block

/// The selected row's title takes the accent and a 3 pt accent bar sits at the
/// leading edge, outside the content's padding. There is no background fill.
///
/// Apply this after the row's padding so the bar lands at the row's edge, and
/// let a meta line set its own muted colour; the modifier's foreground is the
/// title's colour. A title that sets its own explicit `foregroundStyle` keeps
/// it — SwiftUI resolves the innermost style — so the row's title should read
/// the modifier's foreground rather than repeat `DenPodTheme.ink`.
public struct DenPodSelectionMarkModifier: ViewModifier {
    public let isSelected: Bool
    public let accent: Color

    public init(isSelected: Bool, accent: Color) {
        self.isSelected = isSelected
        self.accent = accent
    }

    public func body(content: Content) -> some View {
        content
            .foregroundStyle(isSelected ? accent : DenPodTheme.ink)
            .overlay(alignment: .leading) {
                if isSelected {
                    Rectangle()
                        .fill(accent)
                        .frame(width: 3)
                        .transition(.scale(scale: 0.45).combined(with: .opacity))
                        .accessibilityHidden(true)
                }
            }
            .denPodChange(on: isSelected)
            .accessibilityAddTraits(isSelected ? .isSelected : [])
    }
}

// MARK: - §5.4: one hairline under a block

/// A one-pixel hairline under a block, never between its rows.
///
/// The height is divided by the display scale so the line is one physical
/// pixel on a Retina display rather than a two-pixel band.
public struct DenPodBlockHairlineModifier: ViewModifier {
    @Environment(\.displayScale) private var displayScale

    public init() {}

    public func body(content: Content) -> some View {
        content
            .overlay(alignment: .bottom) {
                Rectangle()
                    .fill(DenPodTheme.hairline)
                    .frame(height: 1 / max(displayScale, 1))
                    .accessibilityHidden(true)
            }
    }
}

public extension View {
    /// §5.4's selection mark: an accent title and a 3 pt leading bar.
    func denPodSelectionMark(isSelected: Bool, accent: Color) -> some View {
        modifier(DenPodSelectionMarkModifier(isSelected: isSelected, accent: accent))
    }

    /// §5.4's block hairline: one pixel, under the block, never per row.
    func denPodBlockHairline() -> some View {
        modifier(DenPodBlockHairlineModifier())
    }
}

// Keep navigation effects on the rendered content. Replacing a view's identity
// would also reset its search field, scroll position and in-flight work.
private struct DenPodArrival<Key: Equatable & Sendable>: ViewModifier {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    let key: Key

    func body(content: Content) -> some View {
        let shouldReduce = reduceMotion
        return content.keyframeAnimator(initialValue: 1.0, trigger: key) { view, phase in
            view.opacity(shouldReduce ? 1 : 0.78 + 0.22 * phase)
                .offset(y: shouldReduce ? 0 : 7 * (1 - phase))
        } keyframes: { _ in
            MoveKeyframe(0.0)
            CubicKeyframe(1.0, duration: 0.224, endVelocity: 0)
        }
    }
}

private struct DenPodChange<Key: Equatable>: ViewModifier {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    let key: Key
    func body(content: Content) -> some View {
        content.animation(reduceMotion ? nil : .easeInOut(duration: 0.18), value: key)
    }
}

extension View {
    func denPodArrival<Key: Equatable & Sendable>(on key: Key) -> some View {
        modifier(DenPodArrival(key: key))
    }

    func denPodChange<Key: Equatable>(on key: Key) -> some View {
        modifier(DenPodChange(key: key))
    }
}

struct DenPodPress: ButtonStyle {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    let cover: Bool
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .opacity(configuration.isPressed ? 0.78 : 1)
            .scaleEffect(configuration.isPressed && !reduceMotion && cover ? 0.975 : 1)
            .animation(reduceMotion ? nil : .easeOut(duration: configuration.isPressed ? 0.08 : 0.16),
                       value: configuration.isPressed)
    }
}
