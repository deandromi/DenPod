// DenPod companion — the animated morphing status medallion for First Install.
//
// One persistent `size x size` medallion whose layers morph smoothly across
// device detection, verified raw backup, Service Mode unlock, 3-partition
// formatting (DENBOOT / DENSTATE / Music JHFS+), firmware & bootstrap writing,
// safe eject, completion checkmark and failure cross. Reuses `DFUCheckmarkShape`
// and `DFUErrorCrossShape` from `DFUMorphingStatusIcon` so every wizard speaks
// one visual language.

import SwiftUI

enum FirstInstallMorphVisualState: Equatable, Sendable {
    case waitingForDevice
    case readyToFormat
    case backingUp(Double?)
    case awaitingUnlock
    case partitioning
    case writingFirmware
    case ejecting
    case ejected
    case failed
}

struct FirstInstallMorphingIcon: View {
    let state: FirstInstallMorphVisualState
    let accent: Color
    var size: CGFloat = 96

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    @State private var checkProgress: CGFloat = 0
    @State private var crossProgress: CGFloat = 0
    @State private var partitionReveal: CGFloat = 0
    @State private var spinStart: Date?
    @State private var spinStartAngle: Double = 0
    @State private var restingAngle: Double = 0

    private var strokeWidth: CGFloat { max(4.5, size * 0.056) }

    private var backupFraction: Double? {
        if case let .backingUp(fraction) = state { return fraction }
        return nil
    }

    private var clampedBackupFraction: Double {
        guard let backupFraction else { return 0 }
        return min(max(backupFraction, 0.05), 1.0)
    }

    private var isPulsing: Bool {
        switch state {
        case .waitingForDevice, .awaitingUnlock, .writingFirmware:
            return true
        case .readyToFormat, .backingUp, .partitioning, .ejecting, .ejected, .failed:
            return false
        }
    }

    private var isOrbitalSpinning: Bool {
        switch state {
        case .backingUp(nil), .writingFirmware, .ejecting:
            return true
        case .waitingForDevice, .readyToFormat, .backingUp, .awaitingUnlock,
             .partitioning, .ejected, .failed:
            return false
        }
    }

    private var isPartitioning: Bool {
        state == .partitioning
    }

    private var ringTrim: CGFloat {
        if case .backingUp(let fraction) = state, fraction != nil {
            return CGFloat(clampedBackupFraction)
        }
        return isOrbitalSpinning ? 0.72 : 1.0
    }

    private var ringColor: Color {
        switch state {
        case .waitingForDevice:
            return accent.opacity(0.35)
        case .readyToFormat, .backingUp, .awaitingUnlock:
            return accent
        case .partitioning:
            return Color.clear
        case .writingFirmware, .ejecting, .ejected:
            return DenPodTheme.roomSync
        case .failed:
            return DenPodTheme.roomEmpty
        }
    }

    private var fillColor: Color {
        switch state {
        case .waitingForDevice, .readyToFormat, .backingUp, .awaitingUnlock, .partitioning:
            return accent.opacity(0.08)
        case .writingFirmware, .ejecting:
            return DenPodTheme.roomSync.opacity(0.08)
        case .ejected:
            return DenPodTheme.roomSync
        case .failed:
            return DenPodTheme.roomEmpty
        }
    }

    private var fillScale: CGFloat {
        switch state {
        case .writingFirmware, .ejecting:
            return 0.62
        case .waitingForDevice, .readyToFormat, .backingUp, .awaitingUnlock,
             .partitioning, .ejected, .failed:
            return 1.0
        }
    }

    private var fillOpacity: Double {
        switch state {
        case .writingFirmware, .ejecting:
            return 0.0
        case .waitingForDevice, .readyToFormat, .backingUp, .awaitingUnlock,
             .partitioning, .ejected, .failed:
            return 1.0
        }
    }

    private var glyphName: String {
        switch state {
        case .waitingForDevice, .readyToFormat:
            return "ipod"
        case .backingUp:
            return "externaldrive.fill"
        case .awaitingUnlock:
            return "lock.open.fill"
        case .partitioning:
            return "internaldrive.fill"
        case .writingFirmware:
            return "cpu"
        case .ejecting:
            return "eject.fill"
        case .ejected, .failed:
            return "ipod"
        }
    }

    private var showsPercentLabel: Bool {
        if case .backingUp(let fraction) = state, fraction != nil { return true }
        return false
    }

    private var iconOpacity: Double {
        if showsPercentLabel { return 0.0 }
        switch state {
        case .waitingForDevice:
            return 0.88
        case .readyToFormat, .backingUp, .awaitingUnlock, .partitioning,
             .writingFirmware, .ejecting:
            return 1.0
        case .ejected, .failed:
            return 0.0
        }
    }

    private var iconColor: Color {
        switch state {
        case .awaitingUnlock, .backingUp, .partitioning:
            return accent
        case .writingFirmware, .ejecting:
            return DenPodTheme.roomSync
        case .waitingForDevice, .readyToFormat, .ejected, .failed:
            return DenPodTheme.ink
        }
    }

    private var accessibilityText: String {
        switch state {
        case .waitingForDevice:
            return "Waiting for iPod"
        case .readyToFormat:
            return "iPod ready to format and partition"
        case .backingUp(let fraction):
            if let fraction {
                let pct = Int((min(max(fraction, 0), 1) * 100).rounded())
                return "Creating verified raw backup, \(pct) percent"
            }
            return "Creating verified raw backup"
        case .awaitingUnlock:
            return "Hold Centre on your DenPod to unlock Service Mode"
        case .partitioning:
            return "Partitioning and formatting iPod"
        case .writingFirmware:
            return "Installing DenPod firmware and first-boot files"
        case .ejecting:
            return "Safely ejecting iPod"
        case .ejected:
            return "iPod partitioned and safely ejected"
        case .failed:
            return "First install step failed"
        }
    }

    var body: some View {
        ZStack {
            pulseRing
            baseTrack
            solidFill
            partitionSegmentsRing
            morphingRing
            centreGlyph
            percentText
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
    }

    // MARK: - layers

    private var pulseRing: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 30.0,
            paused: !isPulsing || reduceMotion
        )) { context in
            let period = 1.65
            let phase = context.date.timeIntervalSinceReferenceDate
                .truncatingRemainder(dividingBy: period) / period
            let active = isPulsing && !reduceMotion
            let pulseColor = state == .writingFirmware ? DenPodTheme.roomSync : accent

            Circle()
                .stroke(pulseColor, lineWidth: strokeWidth * 0.85)
                .frame(width: size, height: size)
                .scaleEffect(0.95 + 0.32 * phase)
                .opacity(active ? 0.42 * (1.0 - phase) : 0.0)
                .accessibilityHidden(true)
        }
    }

    private var baseTrack: some View {
        Circle()
            .stroke(DenPodTheme.hairline.opacity(0.35), lineWidth: strokeWidth)
            .frame(width: size, height: size)
            .accessibilityHidden(true)
    }

    private var solidFill: some View {
        Circle()
            .fill(fillColor)
            .frame(width: size, height: size)
            .scaleEffect(fillScale)
            .opacity(fillOpacity)
            .animation(.spring(response: 0.48, dampingFraction: 0.78), value: state)
            .accessibilityHidden(true)
    }

    /// Signature partitioning visualization: carves out three color-coded
    /// DenPod partition arcs (DENBOOT in accent, DENSTATE in roomError blue,
    /// and Music JHFS+ in roomSync green) with a smooth rotating write head.
    private var partitionSegmentsRing: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 60.0,
            paused: !isPartitioning || reduceMotion
        )) { context in
            let sweep = reduceMotion
                ? 0.0
                : (context.date.timeIntervalSinceReferenceDate * 145.0)
                    .truncatingRemainder(dividingBy: 360.0)
            let reveal = isPartitioning ? partitionReveal : 0.0

            ZStack {
                // Segment 1: DENBOOT (135M)
                Circle()
                    .trim(from: 0.02, to: 0.02 + 0.18 * reveal)
                    .stroke(
                        accent,
                        style: StrokeStyle(lineWidth: strokeWidth, lineCap: .round)
                    )

                // Segment 2: DENSTATE (68M, 0xDF / DNB1)
                Circle()
                    .trim(from: 0.24, to: 0.24 + 0.14 * reveal)
                    .stroke(
                        DenPodTheme.roomError,
                        style: StrokeStyle(lineWidth: strokeWidth, lineCap: .round)
                    )

                // Segment 3: Music JHFS+ (remaining space)
                Circle()
                    .trim(from: 0.42, to: 0.42 + 0.54 * reveal)
                    .stroke(
                        DenPodTheme.roomSync,
                        style: StrokeStyle(lineWidth: strokeWidth, lineCap: .round)
                    )

                // Subtle write-head highlight sweeping around the three partitions.
                if isPartitioning && !reduceMotion {
                    Circle()
                        .trim(from: 0.0, to: 0.11)
                        .stroke(
                            Color.white.opacity(0.65),
                            style: StrokeStyle(lineWidth: strokeWidth * 0.55, lineCap: .round)
                        )
                        .rotationEffect(.degrees(sweep))
                }
            }
            .frame(width: size, height: size)
            .rotationEffect(.degrees(-90))
            .opacity(isPartitioning ? 1.0 : 0.0)
            .animation(.easeOut(duration: 0.35), value: isPartitioning)
            .accessibilityHidden(true)
        }
    }

    private var morphingRing: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 60.0,
            paused: !isOrbitalSpinning || reduceMotion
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
                .opacity(isPartitioning ? 0.0 : 1.0)
                .animation(.spring(response: 0.46, dampingFraction: 0.78), value: state)
                .animation(.easeOut(duration: 0.24), value: clampedBackupFraction)
                .accessibilityHidden(true)
        }
    }

    private var centreGlyph: some View {
        TimelineView(.animation(
            minimumInterval: 1.0 / 30.0,
            paused: (state != .ejecting && state != .partitioning) || reduceMotion
        )) { context in
            let t = context.date.timeIntervalSinceReferenceDate
            let ejectLift: CGFloat = (state == .ejecting && !reduceMotion)
                ? CGFloat(-sin((t * 2.4).truncatingRemainder(dividingBy: .pi)) * 6.0)
                : 0
            let partitionBreathe: CGFloat = (state == .partitioning && !reduceMotion)
                ? CGFloat(1.0 + 0.05 * sin(t * 3.8))
                : 1.0

            Image(systemName: glyphName)
                .font(.system(size: size * 0.35, weight: .semibold))
                .foregroundStyle(iconColor)
                .scaleEffect((state == .ejected || state == .failed ? 0.55 : 1.0) * partitionBreathe)
                .offset(y: ejectLift)
                .opacity(iconOpacity)
                .animation(.spring(response: 0.45, dampingFraction: 0.78), value: state)
                .accessibilityHidden(true)
        }
    }

    private var percentText: some View {
        let pct = Int((clampedBackupFraction * 100).rounded())
        return Text("\(pct)%")
            .font(DenPodTheme.infoFont.monospacedDigit().weight(.semibold))
            .foregroundStyle(DenPodTheme.ink)
            .opacity(showsPercentLabel ? 1.0 : 0.0)
            .scaleEffect(showsPercentLabel ? 1.0 : 0.75)
            .animation(.spring(response: 0.38, dampingFraction: 0.8), value: showsPercentLabel)
            .accessibilityHidden(true)
    }

    @ViewBuilder
    private var reduceMotionSpinner: some View {
        if reduceMotion && (isOrbitalSpinning || isPartitioning) {
            ProgressView()
                .controlSize(.small)
                .offset(y: size * 0.24)
                .accessibilityHidden(true)
        }
    }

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

    // MARK: - continuous angle & drawn mark sync

    private func spinDegrees(at date: Date) -> Double {
        guard isOrbitalSpinning, !reduceMotion, let spinStart else {
            return restingAngle
        }
        let angle = spinStartAngle + date.timeIntervalSince(spinStart) * 340.0
        return angle.truncatingRemainder(dividingBy: 360)
    }

    private func normalizedAngle(_ angle: Double) -> Double {
        let remainder = angle.truncatingRemainder(dividingBy: 360)
        return remainder < 0 ? remainder + 360 : remainder
    }

    private func prepareInitialState() {
        if isOrbitalSpinning && spinStart == nil {
            spinStart = Date()
            spinStartAngle = restingAngle
        }
        syncAnimations(for: state)
    }

    private func handleStateChange(
        from oldValue: FirstInstallMorphVisualState,
        to newValue: FirstInstallMorphVisualState
    ) {
        let wasSpinning = Self.isOrbital(oldValue)
        let nowSpinning = Self.isOrbital(newValue)

        if nowSpinning && !wasSpinning {
            spinStart = Date()
            spinStartAngle = restingAngle
        } else if !nowSpinning && wasSpinning {
            if let spinStart, !reduceMotion {
                restingAngle = normalizedAngle(
                    spinStartAngle + Date().timeIntervalSince(spinStart) * 340.0
                )
            }
            spinStart = nil
        }
        syncAnimations(for: newValue)
    }

    private static func isOrbital(_ value: FirstInstallMorphVisualState) -> Bool {
        switch value {
        case .backingUp(nil), .writingFirmware, .ejecting:
            return true
        case .waitingForDevice, .readyToFormat, .backingUp, .awaitingUnlock,
             .partitioning, .ejected, .failed:
            return false
        }
    }

    private func syncAnimations(for newState: FirstInstallMorphVisualState) {
        if newState == .partitioning {
            if reduceMotion {
                partitionReveal = 1.0
            } else {
                partitionReveal = 0.0
                withAnimation(.easeOut(duration: 0.72)) {
                    partitionReveal = 1.0
                }
            }
        } else if partitionReveal != 0 {
            partitionReveal = 0
        }

        switch newState {
        case .ejected:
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
        case .waitingForDevice, .readyToFormat, .backingUp, .awaitingUnlock,
             .partitioning, .writingFirmware, .ejecting:
            if checkProgress != 0 {
                withAnimation(.easeOut(duration: 0.18)) { checkProgress = 0 }
            }
            if crossProgress != 0 {
                withAnimation(.easeOut(duration: 0.18)) { crossProgress = 0 }
            }
        }
    }
}
