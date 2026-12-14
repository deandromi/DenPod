// DenPod companion — the DenPod-themed atmospheric backdrop for First Install.
//
// Layers the museum canvas (`DenPodTheme.canvas`) with warm terracotta / user
// accent studio light, subtly rotating concentric vinyl-record grooves and, on
// the welcome splash and completion celebration, gentle rising open-roof motes
// echoing `VinylRoomView`. Every motion pauses cleanly under Reduce Motion and
// adapts automatically to Light and Dark appearances without dimming text.

import SwiftUI

struct FirstInstallSplashBackground: View {
    let stage: FirstInstallStage
    let accent: DenPodAccent

    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private var isCelebratory: Bool {
        stage == .welcome || stage == .complete
    }

    private var primaryGlowColor: Color {
        stage == .complete ? DenPodTheme.roomSync : accent.color
    }

    private var secondaryGlowColor: Color {
        stage == .dfu ? DenPodTheme.roomError : DenPodAccent.terracotta.color
    }

    var body: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 30.0,
            paused: reduceMotion
        )) { context in
            let elapsed = reduceMotion ? 0.0 : context.date.timeIntervalSinceReferenceDate
            let driftX = sin(elapsed * 0.28) * 28.0
            let driftY = cos(elapsed * 0.22) * 18.0
            let spinRadians = (elapsed * (2.0 * .pi / 38.0))
                .truncatingRemainder(dividingBy: 2.0 * .pi)

            ZStack {
                DenPodTheme.canvas

                // Warm studio ambient light bloom anchored behind the hero.
                RadialGradient(
                    colors: [
                        primaryGlowColor.opacity(colorScheme == .dark ? 0.20 : 0.12),
                        primaryGlowColor.opacity(colorScheme == .dark ? 0.06 : 0.03),
                        Color.clear,
                    ],
                    center: UnitPoint(x: 0.5, y: stage == .welcome ? 0.28 : 0.24),
                    startRadius: 16,
                    endRadius: 340
                )
                .offset(x: driftX, y: driftY)

                // Soft counterpoint warmth along the lower trailing corner.
                RadialGradient(
                    colors: [
                        secondaryGlowColor.opacity(colorScheme == .dark ? 0.12 : 0.08),
                        Color.clear,
                    ],
                    center: UnitPoint(x: 0.86, y: 0.88),
                    startRadius: 10,
                    endRadius: 280
                )
                .offset(x: -driftX * 0.6, y: -driftY * 0.6)

                // Subtle concentric vinyl grooves & specular tonearm sweep.
                Canvas { canvasContext, size in
                    let heroY = stage == .welcome ? size.height * 0.31 : size.height * 0.26
                    let center = CGPoint(x: size.width * 0.5, y: heroY)
                    let baseStroke = DenPodTheme.ink.opacity(colorScheme == .dark ? 0.065 : 0.055)
                    let sheenStroke = primaryGlowColor.opacity(colorScheme == .dark ? 0.14 : 0.10)

                    let radii: [CGFloat] = [96, 134, 174, 216, 260, 306, 354]
                    for (index, radius) in radii.enumerated() {
                        let rect = CGRect(
                            x: center.x - radius,
                            y: center.y - radius,
                            width: radius * 2,
                            height: radius * 2
                        )
                        let fade = max(0.25, 1.0 - Double(index) * 0.11)
                        canvasContext.stroke(
                            Path(ellipseIn: rect),
                            with: .color(baseStroke.opacity(fade)),
                            lineWidth: index == 0 ? 1.0 : 0.75
                        )

                        // Opposing glossy vinyl light arcs rotating slowly.
                        let arcOffset = spinRadians + Double(index) * 0.18
                        for half in [0.0, Double.pi] {
                            var sheen = Path()
                            sheen.addArc(
                                center: center,
                                radius: radius,
                                startAngle: .radians(arcOffset + half),
                                endAngle: .radians(arcOffset + half + 0.55),
                                clockwise: false
                            )
                            canvasContext.stroke(
                                sheen,
                                with: .color(sheenStroke.opacity(fade)),
                                style: StrokeStyle(lineWidth: 1.15, lineCap: .round)
                            )
                        }
                    }

                    // Gentle floating studio motes on Welcome and Complete.
                    if isCelebratory {
                        drawFloatingMotes(
                            in: &canvasContext,
                            size: size,
                            elapsed: elapsed,
                            color: primaryGlowColor
                        )
                    }
                }
            }
            .animation(.easeInOut(duration: 0.65), value: stage)
        }
        .ignoresSafeArea()
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    private func drawFloatingMotes(
        in context: inout GraphicsContext,
        size: CGSize,
        elapsed: Double,
        color: Color
    ) {
        let anchors: [(x: CGFloat, speed: Double, radius: CGFloat, phase: Double)] = [
            (0.14, 11.0, 3.2, 0.12),
            (0.24, 14.5, 2.4, 0.48),
            (0.36, 12.8, 2.8, 0.81),
            (0.66, 13.6, 2.6, 0.29),
            (0.78, 11.8, 3.4, 0.64),
            (0.88, 15.2, 2.2, 0.93),
        ]

        for (index, mote) in anchors.enumerated() {
            let progress: Double
            if reduceMotion {
                progress = 0.25 + Double(index) * 0.11
            } else {
                let raw = (elapsed / mote.speed + mote.phase).truncatingRemainder(dividingBy: 1.0)
                progress = raw < 0 ? raw + 1.0 : raw
            }

            let y = size.height * (0.90 - CGFloat(progress) * 0.78)
            let sway = reduceMotion
                ? 0.0
                : sin(progress * 2.0 * .pi + mote.phase * 6.0) * 14.0
            let x = size.width * mote.x + CGFloat(sway)
            let alpha = sin(progress * .pi) * (colorScheme == .dark ? 0.28 : 0.22)

            let circle = Path(ellipseIn: CGRect(
                x: x - mote.radius,
                y: y - mote.radius,
                width: mote.radius * 2,
                height: mote.radius * 2
            ))
            context.fill(circle, with: .color(color.opacity(alpha * 0.45)))
            context.stroke(circle, with: .color(color.opacity(alpha)), lineWidth: 0.9)
        }
    }
}
