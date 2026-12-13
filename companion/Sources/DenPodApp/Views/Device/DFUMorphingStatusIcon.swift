// DenPod companion — the animated DFU status medallion.
//
// One `size x size` medallion whose layers morph continuously across
// scanning, detected, flashing, succeeded and failed: the solid fill
// contracts into the spinning loader arc, then blooms back behind the
// drawn checkmark (or the error cross). No layer is swapped outright;
// every value below is driven by `state` with the spring named on it.

import SwiftUI

enum DFUMorphVisualState: Equatable, Sendable, CaseIterable {
    case scanning
    case detected
    case flashing
    case succeeded
    case failed
}

struct DFUMorphingStatusIcon: View {
    let state: DFUMorphVisualState
    let accent: Color
    var size: CGFloat = 92

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    @State private var checkProgress: CGFloat = 0
    @State private var crossProgress: CGFloat = 0
    /// Accumulated spin: the date and angle the current flashing period
    /// started at, so the arc neither jumps on entry nor on exit.
    @State private var spinStart: Date?
    @State private var spinStartAngle: Double = 0
    /// The angle the arc froze at when flashing ended; a full circle
    /// reads identically at any angle, so the trim can close here.
    @State private var restingAngle: Double = 0

    private var strokeWidth: CGFloat { max(4.5, size * 0.055) }

    private var ringTrim: CGFloat { state == .flashing ? 0.72 : 1.0 }

    private var ringColor: Color {
        switch state {
        case .scanning:
            accent.opacity(0.35)
        case .detected, .flashing, .succeeded:
            DenPodTheme.roomSync
        case .failed:
            DenPodTheme.roomEmpty
        }
    }

    private var fillColor: Color {
        switch state {
        case .scanning:
            accent.opacity(0.08)
        case .detected, .succeeded:
            DenPodTheme.roomSync
        case .flashing:
            DenPodTheme.roomSync.opacity(0.08)
        case .failed:
            DenPodTheme.roomEmpty
        }
    }

    /// Detected -> flashing contracts and fades the solid fill out so
    /// the ring alone reads as the loader; flashing -> succeeded (or
    /// failed) blooms it back behind the drawn mark.
    private var fillScale: CGFloat { state == .flashing ? 0.56 : 1.0 }
    private var fillOpacity: Double { state == .flashing ? 0.0 : 1.0 }

    private var iconScale: CGFloat {
        switch state {
        case .scanning:
            1.0
        case .detected:
            1.08
        case .flashing, .succeeded, .failed:
            0.55
        }
    }

    /// Fading fully to 0.0 in flashing makes the spinner unmistakably a
    /// loader; the drawn checkmark and cross replace the glyph after it.
    private var iconOpacity: Double {
        switch state {
        case .scanning:
            0.92
        case .detected:
            1.0
        case .flashing, .succeeded, .failed:
            0.0
        }
    }

    private var iconColor: Color {
        state == .detected ? .white : DenPodTheme.ink
    }

    private var accessibilityText: String {
        switch state {
        case .scanning:
            "Scanning for DFU device"
        case .detected:
            "iPod detected in DFU mode"
        case .flashing:
            "Installing bootloader"
        case .succeeded:
            "Bootloader installed"
        case .failed:
            "Bootloader installation failed"
        }
    }

    var body: some View {
        ZStack {
            // Scanning pulse: expands 0.95 -> 1.28 while fading
            // 0.45 -> 0, hidden cleanly outside scanning.
            TimelineView(.animation(
                minimumInterval: 1.0 / 30.0,
                paused: state != .scanning || reduceMotion
            )) { context in
                let period: Double = 1.6
                let phase = context.date.timeIntervalSinceReferenceDate
                    .truncatingRemainder(dividingBy: period) / period
                let isScanning = state == .scanning && !reduceMotion

                Circle()
                    .stroke(accent, lineWidth: strokeWidth)
                    .frame(width: size, height: size)
                    .scaleEffect(0.95 + (1.28 - 0.95) * phase)
                    .opacity(isScanning ? 0.45 * (1.0 - phase) : 0.0)
                    .accessibilityHidden(true)
            }

            // Base track, always present under the morphing ring.
            Circle()
                .stroke(DenPodTheme.hairline.opacity(0.35), lineWidth: strokeWidth)
                .frame(width: size, height: size)
                .accessibilityHidden(true)

            // Solid inner medallion fill.
            Circle()
                .fill(fillColor)
                .frame(width: size, height: size)
                .scaleEffect(fillScale)
                .opacity(fillOpacity)
                .animation(.spring(response: 0.48, dampingFraction: 0.78), value: state)
                .accessibilityHidden(true)

            // Continuous morphing outer ring: full circle trims to a
            // three-quarter spinning arc, then closes again.
            TimelineView(.animation(
                minimumInterval: 1.0 / 60.0,
                paused: state != .flashing || reduceMotion
            )) { context in
                Circle()
                    .trim(from: 0, to: ringTrim)
                    .stroke(
                        ringColor,
                        style: StrokeStyle(
                            lineWidth: strokeWidth,
                            lineCap: .round,
                            lineJoin: .round
                        )
                    )
                    .frame(width: size, height: size)
                    .rotationEffect(.degrees(spinDegrees(at: context.date) - 90))
                    .animation(.spring(response: 0.45, dampingFraction: 0.78), value: state)
                    .accessibilityHidden(true)
            }

            // Centre device glyph.
            Image(systemName: "ipod")
                .font(.system(size: size * 0.38, weight: .semibold))
                .foregroundStyle(iconColor)
                .scaleEffect(iconScale)
                .opacity(iconOpacity)
                .animation(.spring(response: 0.48, dampingFraction: 0.78), value: state)
                .accessibilityHidden(true)

            // With Reduce Motion the spinning arc stands still, so a
            // native spinner carries the flashing state instead.
            if state == .flashing && reduceMotion {
                ProgressView()
                    .controlSize(.small)
                    .accessibilityHidden(true)
            }

            // Drawn checkmark and error cross; their trim progress is
            // animated in `syncDrawnProgress(for:)`.
            DFUCheckmarkShape()
                .trim(from: 0, to: checkProgress)
                .stroke(
                    Color.white,
                    style: StrokeStyle(
                        lineWidth: strokeWidth,
                        lineCap: .round,
                        lineJoin: .round
                    )
                )
                .frame(width: size, height: size)
                .accessibilityHidden(true)

            DFUErrorCrossShape()
                .trim(from: 0, to: crossProgress)
                .stroke(
                    Color.white,
                    style: StrokeStyle(
                        lineWidth: strokeWidth,
                        lineCap: .round,
                        lineJoin: .round
                    )
                )
                .frame(width: size, height: size)
                .accessibilityHidden(true)
        }
        .frame(width: size, height: size)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(accessibilityText)
        .onAppear { prepareInitialState() }
        .onChange(of: state) { oldValue, newValue in
            handleStateChange(from: oldValue, to: newValue)
        }
    }

    /// Continuous spin angle for the flashing arc. Accumulated from
    /// the moment flashing began (plus the angle it froze at last
    /// time), so entry continues from the resting angle and exit
    /// freezes in place for the trim to close — no jump either way.
    private func spinDegrees(at date: Date) -> Double {
        guard state == .flashing, !reduceMotion, let spinStart else {
            return restingAngle
        }
        let angle = spinStartAngle + date.timeIntervalSince(spinStart) * 360.0
        return angle.truncatingRemainder(dividingBy: 360)
    }

    private func normalizedAngle(_ angle: Double) -> Double {
        let remainder = angle.truncatingRemainder(dividingBy: 360)
        return remainder < 0 ? remainder + 360 : remainder
    }

    private func prepareInitialState() {
        if state == .flashing && spinStart == nil {
            spinStart = Date()
            spinStartAngle = restingAngle
        }
        syncDrawnProgress(for: state)
    }

    private func handleStateChange(from oldValue: DFUMorphVisualState, to newValue: DFUMorphVisualState) {
        if newValue == .flashing {
            spinStart = Date()
            spinStartAngle = restingAngle
        } else if oldValue == .flashing {
            if let spinStart, !reduceMotion {
                restingAngle = normalizedAngle(
                    spinStartAngle + Date().timeIntervalSince(spinStart) * 360.0
                )
            }
            spinStart = nil
        }
        syncDrawnProgress(for: newValue)
    }

    private func syncDrawnProgress(for newState: DFUMorphVisualState) {
        switch newState {
        case .succeeded:
            crossProgress = 0
            if reduceMotion {
                checkProgress = 1
            } else {
                withAnimation(.easeOut(duration: 0.36).delay(0.10)) {
                    checkProgress = 1
                }
            }
        case .failed:
            checkProgress = 0
            if reduceMotion {
                crossProgress = 1
            } else {
                withAnimation(.easeOut(duration: 0.32).delay(0.08)) {
                    crossProgress = 1
                }
            }
        case .scanning, .detected, .flashing:
            if checkProgress != 0 {
                withAnimation(.easeOut(duration: 0.2)) { checkProgress = 0 }
            }
            if crossProgress != 0 {
                withAnimation(.easeOut(duration: 0.2)) { crossProgress = 0 }
            }
        }
    }
}

/// A balanced rounded checkmark inside the medallion rect.
struct DFUCheckmarkShape: Shape {
    func path(in rect: CGRect) -> Path {
        var path = Path()
        path.move(to: CGPoint(x: rect.minX + rect.width * 0.28, y: rect.minY + rect.height * 0.52))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.44, y: rect.minY + rect.height * 0.66))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.74, y: rect.minY + rect.height * 0.34))
        return path
    }
}

/// A symmetric X inside the medallion rect.
struct DFUErrorCrossShape: Shape {
    func path(in rect: CGRect) -> Path {
        var path = Path()
        path.move(to: CGPoint(x: rect.minX + rect.width * 0.36, y: rect.minY + rect.height * 0.36))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.64, y: rect.minY + rect.height * 0.64))
        path.move(to: CGPoint(x: rect.minX + rect.width * 0.64, y: rect.minY + rect.height * 0.36))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.36, y: rect.minY + rect.height * 0.64))
        return path
    }
}
