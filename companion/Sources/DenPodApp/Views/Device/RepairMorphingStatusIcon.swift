// DenPod companion — the animated repair status medallion.
//
// One `size x size` medallion whose layers morph continuously across
// ready, scanning, backing up, awaiting unlock, repairing, succeeded and
// failed: the solid fill contracts into the spinning loader arc (or the
// determinate backup arc), then blooms back behind the drawn checkmark
// (or the error cross). No layer is swapped outright; every value below
// is driven by `state` with the spring named on it. The checkmark and
// cross shapes are `DFUMorphingStatusIcon`'s, shared rather than redrawn.

import SwiftUI

enum RepairMorphVisualState: Equatable, Sendable, CaseIterable {
    case ready
    case scanning
    case backingUp
    case awaitingUnlock
    case repairing
    case succeeded
    case failed
}

struct RepairMorphingStatusIcon: View {
    let state: RepairMorphVisualState
    var progress: Double? = nil
    let accent: Color
    var size: CGFloat = 92

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    @State private var checkProgress: CGFloat = 0
    @State private var crossProgress: CGFloat = 0
    /// Accumulated spin: the date and angle the current spinning period
    /// started at, so the arc neither jumps on entry nor on exit.
    @State private var spinStart: Date?
    @State private var spinStartAngle: Double = 0
    /// The angle the arc froze at when spinning ended; a full circle
    /// reads identically at any angle, so the trim can close here.
    @State private var restingAngle: Double = 0

    private var strokeWidth: CGFloat { max(4.5, size * 0.055) }

    /// The determinate backup arc's fraction, kept off the very ends so a
    /// just-started backup already shows a nub of arc.
    private var clampedProgress: Double {
        guard let progress else { return 0 }
        return min(max(progress, 0.04), 1)
    }

    /// True while the ring is the indeterminate 0.72 spinning arc: every
    /// repair, and a backup whose fraction is not known yet.
    private var isSpinning: Bool {
        state == .repairing || (state == .backingUp && progress == nil)
    }

    private var ringTrim: CGFloat {
        if state == .backingUp, progress != nil {
            return CGFloat(clampedProgress)
        }
        return isSpinning ? 0.72 : 1.0
    }

    private var ringColor: Color {
        switch state {
        case .ready, .scanning:
            accent.opacity(0.35)
        case .backingUp, .awaitingUnlock:
            accent
        case .repairing, .succeeded:
            DenPodTheme.roomSync
        case .failed:
            DenPodTheme.roomEmpty
        }
    }

    private var fillColor: Color {
        switch state {
        case .ready, .scanning, .backingUp, .awaitingUnlock:
            accent.opacity(0.08)
        case .repairing:
            DenPodTheme.roomSync.opacity(0.08)
        case .succeeded:
            DenPodTheme.roomSync
        case .failed:
            DenPodTheme.roomEmpty
        }
    }

    /// Repairing contracts and fades the solid fill out so the ring alone
    /// reads as the loader; succeeded (or failed) blooms it back behind
    /// the drawn mark.
    private var fillScale: CGFloat { state == .repairing ? 0.56 : 1.0 }
    private var fillOpacity: Double { state == .repairing ? 0.0 : 1.0 }

    private var glyphName: String {
        switch state {
        case .ready:
            "shield"
        case .awaitingUnlock:
            "lock.open.fill"
        case .scanning, .backingUp, .repairing, .succeeded, .failed:
            "ipod"
        }
    }

    private var glyphFontSize: CGFloat {
        state == .awaitingUnlock ? size * 0.34 : size * 0.38
    }

    private var iconScale: CGFloat {
        switch state {
        case .ready, .scanning, .awaitingUnlock:
            1.0
        case .backingUp, .repairing, .succeeded, .failed:
            0.55
        }
    }

    /// Fading fully out for backing up, repairing and the drawn marks
    /// makes the arc (or the percent text) the whole story there.
    private var iconOpacity: Double {
        switch state {
        case .ready, .scanning:
            0.92
        case .awaitingUnlock:
            1.0
        case .backingUp, .repairing, .succeeded, .failed:
            0.0
        }
    }

    private var iconColor: Color {
        state == .awaitingUnlock ? accent : DenPodTheme.ink
    }

    private var isPulsing: Bool {
        state == .scanning || state == .awaitingUnlock
    }

    private var showsReduceMotionSpinner: Bool {
        reduceMotion
            && (state == .repairing || (state == .backingUp && progress == nil))
    }

    private var accessibilityText: String {
        switch state {
        case .ready:
            "Ready to repair"
        case .scanning:
            "Scanning device"
        case .backingUp:
            if progress != nil {
                "Backing up, \(Int((clampedProgress * 100).rounded())) percent"
            } else {
                "Backing up device"
            }
        case .awaitingUnlock:
            "Waiting for the device to unlock"
        case .repairing:
            "Repairing device"
        case .succeeded:
            "Repair succeeded"
        case .failed:
            "Repair failed"
        }
    }

    var body: some View {
        ZStack {
            pulseRing
            baseTrack
            solidFill
            morphingRing
            centreGlyph
            determinateProgressText
            reduceMotionSpinner
            drawnCheckmark
            drawnCross
        }
        .frame(width: size, height: size)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(accessibilityText)
        .onAppear { prepareInitialState() }
        .onChange(of: state) { oldValue, newValue in
            handleStateChange(from: oldValue, to: newValue)
        }
        .onChange(of: progress) { _, _ in
            handleProgressChange()
        }
    }

    // MARK: - layers

    /// Expands 0.95 -> 1.28 while fading 0.45 -> 0 over 1.6 s, for
    /// scanning and for the wait at the unlock prompt.
    private var pulseRing: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 30.0,
            paused: !isPulsing || reduceMotion
        )) { context in
            let period: Double = 1.6
            let elapsed: Double = context.date.timeIntervalSinceReferenceDate
            let phase: Double = elapsed.truncatingRemainder(dividingBy: period) / period
            let pulseScale: CGFloat = CGFloat(0.95 + 0.33 * phase)
            let pulseOpacity: Double = isPulsing && !reduceMotion
                ? 0.45 * (1.0 - phase) : 0.0

            Circle()
                .stroke(accent, lineWidth: strokeWidth)
                .frame(width: size, height: size)
                .scaleEffect(pulseScale)
                .opacity(pulseOpacity)
                .accessibilityHidden(true)
        }
    }

    /// Always present under the morphing ring.
    private var baseTrack: some View {
        Circle()
            .stroke(DenPodTheme.hairline.opacity(0.35), lineWidth: strokeWidth)
            .frame(width: size, height: size)
            .accessibilityHidden(true)
    }

    /// The solid inner medallion fill.
    private var solidFill: some View {
        Circle()
            .fill(fillColor)
            .frame(width: size, height: size)
            .scaleEffect(fillScale)
            .opacity(fillOpacity)
            .animation(.spring(response: 0.48, dampingFraction: 0.78), value: state)
            .accessibilityHidden(true)
    }

    /// A determinate backup arc, a three-quarter spinning arc, or a full
    /// circle that closes again.
    private var morphingRing: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 60.0,
            paused: !isSpinning || reduceMotion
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
    }

    /// Shield when ready, the device while scanning, the open lock while
    /// awaiting unlock — breathing gently there.
    private var centreGlyph: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 30.0,
            paused: state != .awaitingUnlock || reduceMotion
        )) { context in
            glyphImage(breathingScaleAt: context.date)
        }
    }

    private func glyphImage(breathingScaleAt date: Date) -> some View {
        let breathing: CGFloat
        if state == .awaitingUnlock && !reduceMotion {
            let time: Double = date.timeIntervalSinceReferenceDate
            breathing = 1.0 + 0.08 * CGFloat(sin(2 * Double.pi * time / 2.4))
        } else {
            breathing = 1.0
        }

        return Image(systemName: glyphName)
            .font(.system(size: glyphFontSize, weight: .semibold))
            .foregroundStyle(iconColor)
            .scaleEffect(iconScale * breathing)
            .opacity(iconOpacity)
            .animation(.spring(response: 0.48, dampingFraction: 0.78), value: state)
            .accessibilityHidden(true)
    }

    /// Determinate backup: the fraction as tabular percent text.
    @ViewBuilder
    private var determinateProgressText: some View {
        if state == .backingUp, progress != nil {
            Text("\(Int((clampedProgress * 100).rounded()))%")
                .font(.system(size: size * 0.24, weight: .semibold).monospacedDigit())
                .foregroundStyle(DenPodTheme.ink)
                .animation(.spring(response: 0.48, dampingFraction: 0.78), value: state)
                .accessibilityHidden(true)
        }
    }

    /// With Reduce Motion the spinning arc stands still, so a native
    /// spinner carries the working states instead.
    @ViewBuilder
    private var reduceMotionSpinner: some View {
        if showsReduceMotionSpinner {
            ProgressView()
                .controlSize(.small)
                .accessibilityHidden(true)
        }
    }

    /// Trim progress is animated in `syncDrawnProgress(for:)`.
    private var drawnCheckmark: some View {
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
    }

    private var drawnCross: some View {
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

    // MARK: - spin and drawn marks

    /// Continuous spin angle for the spinning arc. Accumulated from the
    /// moment spinning began (plus the angle it froze at last time), so
    /// entry continues from the resting angle and exit freezes in place
    /// for the trim to close — no jump either way.
    private func spinDegrees(at date: Date) -> Double {
        guard isSpinning, !reduceMotion, let spinStart else {
            return restingAngle
        }
        let angle = spinStartAngle + date.timeIntervalSince(spinStart) * 360.0
        return angle.truncatingRemainder(dividingBy: 360)
    }

    private func normalizedAngle(_ angle: Double) -> Double {
        let remainder = angle.truncatingRemainder(dividingBy: 360)
        return remainder < 0 ? remainder + 360 : remainder
    }

    private func beginSpinningIfNeeded() {
        if isSpinning && spinStart == nil {
            spinStart = Date()
            spinStartAngle = restingAngle
        }
    }

    private func freezeSpinIfNeeded() {
        if let spinStart, !reduceMotion {
            restingAngle = normalizedAngle(
                spinStartAngle + Date().timeIntervalSince(spinStart) * 360.0
            )
        }
        spinStart = nil
    }

    private func prepareInitialState() {
        beginSpinningIfNeeded()
        syncDrawnProgress(for: state)
    }

    private func handleStateChange(from oldValue: RepairMorphVisualState,
                                   to newValue: RepairMorphVisualState) {
        if isSpinning {
            beginSpinningIfNeeded()
        } else if oldValue == .repairing || oldValue == .backingUp {
            freezeSpinIfNeeded()
        }
        syncDrawnProgress(for: newValue)
    }

    /// A backup can gain or lose its fraction without leaving `.backingUp`
    /// (determinate <-> indeterminate), which starts or freezes the spin.
    private func handleProgressChange() {
        if isSpinning {
            beginSpinningIfNeeded()
        } else {
            freezeSpinIfNeeded()
        }
    }

    private func syncDrawnProgress(for newState: RepairMorphVisualState) {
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
        case .ready, .scanning, .backingUp, .awaitingUnlock, .repairing:
            if checkProgress != 0 {
                withAnimation(.easeOut(duration: 0.2)) { checkProgress = 0 }
            }
            if crossProgress != 0 {
                withAnimation(.easeOut(duration: 0.2)) { crossProgress = 0 }
            }
        }
    }
}
