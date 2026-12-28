// DenPod companion — one planned transition cue and its join timeline.

import SwiftUI
import DenPodCompanion

struct TransitionCueRow: View {
    let transition: AudioCraftPlannedTransition
    let accent: Color
    var isPreviewing: Bool = false
    var onPreviewJoin: (() -> Void)? = nil

    private var cue: TransitionCue { transition.cue }

    private var edgeSource: String {
        transition.fromSource == transition.toSource
            ? transition.fromSource.title
            : "\(transition.fromSource.title) → \(transition.toSource.title)"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 7) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text("\(transition.id + 1)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
                    .frame(width: 20, alignment: .trailing)

                VStack(alignment: .leading, spacing: 4) {
                    Text("\(transition.fromTitle) → \(transition.toTitle)")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .fixedSize(horizontal: false, vertical: true)

                    HStack(spacing: 8) {
                        DiscoverBadge(text: cue.style.audioCraftBadgeName,
                                      accent: accent)
                        Text("Edges: \(edgeSource)")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                }

                Spacer(minLength: 12)

                if let onPreviewJoin {
                    DiscoverActionButton(
                        title: isPreviewing ? "Stop Preview" : "Preview Join",
                        systemImage: isPreviewing ? "stop" : "play",
                        small: true,
                        action: onPreviewJoin
                    )
                    .accessibilityLabel(
                        isPreviewing
                            ? "Stop preview of join \(transition.id + 1)"
                            : "Preview join \(transition.id + 1): \(transition.fromTitle) to \(transition.toTitle)"
                    )
                }
            }

            Text(AudioCraftFormat.styleExplanation(
                for: cue,
                from: transition.fromProfile,
                to: transition.toProfile
            ))
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.leading, 30)

            VStack(alignment: .leading, spacing: 6) {
                TransitionJoinTimeline(cue: cue, accent: accent)
                    .frame(maxWidth: 360)

                Text(AudioCraftFormat.transitionTimingSummary(for: cue))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
                    .fixedSize(horizontal: false, vertical: true)

                Text("Why: \(cue.reason)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(.leading, 30)
        }
        .padding(.vertical, 4)
    }
}

/// A quiet schematic of the join: the outgoing tail on the left, the incoming
/// head on the right, and a darkened band for a crossfade overlap.
struct TransitionJoinTimeline: View {
    let cue: TransitionCue
    let accent: Color

    var body: some View {
        VStack(alignment: .leading, spacing: 5) {
            GeometryReader { proxy in
                let width = proxy.size.width
                let overlap = cue.crossfadeMS > 0
                    ? max(16, min(44, width * 0.14))
                    : 0
                let startB = width / 2 - overlap / 2
                let endA = width / 2 + overlap / 2

                ZStack(alignment: .topLeading) {
                    RoundedRectangle(cornerRadius: 3)
                        .fill(DenPodTheme.muted.opacity(0.22))
                        .frame(width: max(0, endA), height: 10)
                        .offset(y: 2)
                    RoundedRectangle(cornerRadius: 3)
                        .fill(accent.opacity(0.22))
                        .frame(width: max(0, width - startB), height: 10)
                        .offset(x: startB, y: 2)
                    if overlap > 0 {
                        RoundedRectangle(cornerRadius: 3)
                            .fill(accent.opacity(0.65))
                            .frame(width: overlap, height: 10)
                            .offset(x: startB, y: 2)
                    }
                    Rectangle()
                        .fill(DenPodTheme.hairline)
                        .frame(width: 1, height: 14)
                        .offset(x: width / 2 - 0.5)
                }
                .accessibilityHidden(true)
            }
            .frame(height: 14)

            HStack {
                Text("A plays")
                Spacer()
                Text(cue.crossfadeMS > 0
                     ? "Overlap \(AudioCraftFormat.seconds(cue.crossfadeMS))"
                     : "Clean join")
                    .foregroundStyle(cue.crossfadeMS > 0 ? accent : DenPodTheme.muted)
                Spacer()
                Text("B plays")
            }
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
        }
        .accessibilityElement(children: .combine)
    }
}
