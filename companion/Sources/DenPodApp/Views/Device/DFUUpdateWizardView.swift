// DenPod companion — the guided DFU bootloader wizard.
//
// Draws `DFUUpdateWizardController` (State/DFUUpdateWizard.swift): Apple
// Device Manager stays paused in the background for the whole session
// while the loop scanner waits for the iPod to enter DFU, then the
// bootloader flashes automatically. The morphing medallion is the one
// centrepiece; every headline below is a drawing of the controller's
// phase, never a second copy of its logic.

import AppKit
import Foundation
import SwiftUI
import DenPodCompanion

struct DFUUpdateWizardView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss

    @State private var controller: DFUUpdateWizardController

    /// The phase-to-medallion mapping, kept as a pure function so the
    /// suites can pin all five cases without drawing the view.
    static func morphVisualState(for phase: DFUUpdateWizardPhase) -> DFUMorphVisualState {
        switch phase {
        case .scanning:
            return .scanning
        case .detected:
            return .detected
        case .flashing:
            return .flashing
        case .succeeded:
            return .succeeded
        case .failed:
            return .failed
        }
    }

    init(monitor: DeviceMonitor) {
        _controller = State(initialValue: DFUUpdateWizardController(
            monitorScanner: { [weak monitor] in
                monitor?.scanNow()
                return monitor?.attachedDevice
            },
            connectedDeviceProvider: { [weak monitor] in
                monitor?.connectedDevice
            }))
    }

    private var morphVisualState: DFUMorphVisualState {
        Self.morphVisualState(for: controller.phase)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                header
                statusRow
                heroCard
                imageSection
                footer
            }
            .frame(minWidth: 520, idealWidth: 540, maxWidth: 560, alignment: .leading)
            .padding(28)
        }
        .background(DenPodTheme.canvas)
        .interactiveDismissDisabled(controller.isFlashing)
        .task {
            await controller.startSession(
                bundledManifest: store.bundledManifest,
                activeManifest: store.activeManifest)
        }
        .onDisappear {
            controller.endSession()
        }
    }

    // MARK: - header and status pills

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Bootloader")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("DFU Update Wizard")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Apple Device Manager is paused in the background while the DFU loop scanner waits for your iPod — the bootloader flashes as soon as DFU is detected.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private var statusRow: some View {
        HStack(spacing: 8) {
            applePausePill
            phasePill
            Spacer(minLength: 0)
        }
    }

    private var applePausePill: some View {
        let snapshot = controller.applePauseSnapshot
        return Group {
            if snapshot.isActive {
                UpdatesChrome.pill(
                    snapshot.pausedCount > 0
                        ? "Apple Device Manager paused (\(snapshot.pausedCount))"
                        : "Apple Device Manager paused",
                    color: DenPodTheme.roomSync)
            } else {
                UpdatesChrome.pill("Apple Device Manager idle", color: DenPodTheme.muted)
            }
        }
    }

    private var phasePill: some View {
        let (text, color) = phasePillContent
        return UpdatesChrome.pill(text, color: color)
    }

    private var phasePillContent: (text: String, color: Color) {
        switch controller.phase {
        case .scanning(let attempt):
            return (attempt > 0
                    ? "DFU loop scanner active · #\(attempt)"
                    : "DFU loop scanner ready",
                    store.accent.color)
        case .detected:
            return ("iPod detected in DFU", DenPodTheme.roomSync)
        case .flashing:
            return ("Flashing bootloader…", DenPodTheme.roomSync)
        case .succeeded:
            return ("Installed", DenPodTheme.roomSync)
        case .failed:
            return ("Installation failed", DenPodTheme.roomEmpty)
        }
    }

    // MARK: - hero card

    private var heroCard: some View {
        VStack(alignment: .center, spacing: 16) {
            DFUMorphingStatusIcon(
                state: morphVisualState,
                accent: store.accent.color,
                size: 92)
                .animation(.spring(response: 0.45, dampingFraction: 0.76),
                           value: morphVisualState)

            heroContent
        }
        .padding(24)
        .frame(maxWidth: .infinity)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 16))
        .overlay {
            RoundedRectangle(cornerRadius: 16)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    @ViewBuilder
    private var heroContent: some View {
        switch controller.phase {
        case .scanning:
            scanningContent
        case .detected(let device):
            detectedContent(device)
        case .flashing(let device):
            flashingContent(device)
        case .succeeded(let result):
            succeededContent(result)
        case .failed(let failure):
            failedContent(failure)
        }
    }

    @ViewBuilder
    private var scanningContent: some View {
        if controller.manifestRefused {
            heroHeadline("DFU update is unavailable")
            heroCopy(controller.manifestStatus
                     ?? "The bootloader image and device version evidence could not be verified.")
        } else if controller.bootloaderImage == nil {
            heroHeadline("Choose a bootloader image")
            heroCopy("The DFU loop scanner starts automatically once a valid bootloader image is selected.")
        } else {
            heroHeadline("Put your iPod into DFU mode")

            HStack(spacing: 8) {
                keycap("Menu")
                Text("+")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                keycap("Select (Centre)")
            }

            heroCopy("Keep the cable connected, then hold Menu + Select together for about 12 seconds until the screen stays dark. Keep holding until this window detects DFU.")

            if let connected = store.monitor.connectedDevice {
                heroNote("Connected as \(connected.name) — holding Menu + Select restarts directly into DFU.")
            }
            if controller.isBusyAccessingUSB {
                heroNote("DFU device spotted on USB — pausing Apple helpers and claiming access…")
            }
        }
    }

    private func detectedContent(_ device: DFUDetectedDevice) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("iPod found in DFU mode")
            heroCopy("You can release Menu + Select. Starting bootloader installation…")
            UpdatesChrome.pill(
                "\(device.modelName) · \(device.usbIdentifierText) · \(device.mode)",
                color: DenPodTheme.roomSync)
        }
    }

    private func flashingContent(_ device: DFUDetectedDevice) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Installing bootloader…")
            heroCopy("Flashing \(controller.bootloaderImage?.lastPathComponent ?? "bootloader") to \(device.modelName). Keep the cable connected — do not unplug.")
        }
    }

    private func succeededContent(_ result: DFUFlashSuccess) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Bootloader installed")
            heroCopy("Your iPod is leaving DFU and restarting automatically. Apple Device Manager will resume when you close this wizard.")

            VStack(alignment: .leading, spacing: 8) {
                UpdatesChrome.infoRow("Image", result.imageName)
                UpdatesChrome.infoRow(
                    "Device",
                    "\(result.device.modelName) · \(result.device.usbIdentifierText)")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .frame(maxWidth: .infinity)
    }

    private func failedContent(_ failure: DFUFlashFailure) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Bootloader installation failed")
            heroCopy(failure.message, color: DenPodTheme.ink)
            heroCopy("Check the cable, keep the iPod connected, and click Try Again to scan for DFU again.")
        }
    }

    private func heroHeadline(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.headingFont)
            .foregroundStyle(DenPodTheme.ink)
            .multilineTextAlignment(.center)
            .fixedSize(horizontal: false, vertical: true)
    }

    private func heroCopy(_ text: String, color: Color = DenPodTheme.muted) -> some View {
        Text(text)
            .font(DenPodTheme.infoFont)
            .foregroundStyle(color)
            .multilineTextAlignment(.center)
            .fixedSize(horizontal: false, vertical: true)
    }

    private func heroNote(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
            .multilineTextAlignment(.center)
            .fixedSize(horizontal: false, vertical: true)
    }

    private func keycap(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.metaFont.weight(.semibold))
            .foregroundStyle(DenPodTheme.ink)
            .padding(.horizontal, 12)
            .padding(.vertical, 6)
            .background(DenPodTheme.canvas, in: Capsule())
            .overlay {
                Capsule().stroke(DenPodTheme.hairline.opacity(0.8), lineWidth: 1)
            }
    }

    // MARK: - image and technical details

    private var imageSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Text("Image")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .frame(width: 96, alignment: .leading)

                Text(controller.bootloaderImage?.lastPathComponent ?? "None selected")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                    .truncationMode(.middle)

                Spacer(minLength: 12)

                Button(controller.bootloaderImage == nil
                       ? "Choose Image…"
                       : "Choose Another Image…") {
                    chooseImage()
                }
                .buttonStyle(.glass)
                .disabled(!controller.canChangeImage)
                .help("Choose a bootloader image (.ipod, .dfu, .bin or .img). The DFU scanner starts once a valid image is selected.")
            }

            if controller.manifestRefused, let manifestStatus = controller.manifestStatus {
                Text(manifestStatus)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            }

            UpdatesChrome.technicalDetails("Technical details") {
                if let manifestStatus = controller.manifestStatus {
                    UpdatesChrome.monoLine(manifestStatus)
                }
                if !controller.applePauseSnapshot.pausedProcessNames.isEmpty {
                    UpdatesChrome.monoLine(
                        "Paused: \(controller.applePauseSnapshot.pausedProcessNames.joined(separator: ", "))")
                }
                if let diagnostic = controller.lastScanDiagnostic, !diagnostic.isEmpty {
                    UpdatesChrome.monoLine(diagnostic)
                }
                switch controller.phase {
                case .succeeded(let result) where !result.transcript.isEmpty:
                    UpdatesChrome.monoLine(result.transcript)
                case .failed(let failure) where !failure.detail.isEmpty:
                    UpdatesChrome.monoLine(failure.detail)
                case .scanning, .detected, .flashing, .succeeded, .failed:
                    EmptyView()
                }
            }
        }
    }

    private func chooseImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the bootloader image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = UpdatesChrome.imageContentTypes(
            forExtensions: ["ipod", "dfu", "bin", "img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        controller.selectImage(
            url,
            bundledManifest: store.bundledManifest,
            activeManifest: store.activeManifest)
    }

    // MARK: - footer

    private var footer: some View {
        HStack(alignment: .center, spacing: 12) {
            switch controller.phase {
            case .succeeded:
                succeededFooter
            case .failed:
                failedFooter
            case .scanning, .detected, .flashing:
                activeFooter
            }
        }
    }

    @ViewBuilder
    private var succeededFooter: some View {
        Spacer()
        Button("Done") {
            controller.endSession()
            dismiss()
        }
        .buttonStyle(.glassProminent)
        .tint(store.accent.color)
        .keyboardShortcut(.defaultAction)
    }

    @ViewBuilder
    private var failedFooter: some View {
        Button("Close") {
            controller.endSession()
            dismiss()
        }
        .buttonStyle(.glass)
        .keyboardShortcut(.cancelAction)

        Spacer()

        Button("Try Again") {
            controller.retry()
        }
        .buttonStyle(.glassProminent)
        .tint(store.accent.color)
        .keyboardShortcut(.defaultAction)
    }

    @ViewBuilder
    private var activeFooter: some View {
        Button("Cancel") {
            controller.endSession()
            dismiss()
        }
        .buttonStyle(.glass)
        .keyboardShortcut(.cancelAction)
        .disabled(!controller.canDismiss)

        Spacer()

        Text("Apple Device Manager resumes automatically on close.")
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
    }
}
