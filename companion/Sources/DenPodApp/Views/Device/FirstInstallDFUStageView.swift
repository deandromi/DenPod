// DenPod companion — Stage 3 of First Install: the guided DFU bootloader
// installation (`--bl-inst` only). Kept as its own flat editorial view so
// FirstInstallWizardView stays a small coordinator of stages.

import AppKit
import Foundation
import SwiftUI
import DenPodCompanion

struct FirstInstallDFUStageView: View {
    let controller: FirstInstallWizardController
    let store: CompanionStore
    let onCancel: () -> Void

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private var dfuVisualState: DFUMorphVisualState {
        DFUUpdateWizardView.morphVisualState(for: controller.dfuController.phase)
    }

    var body: some View {
        let dfu = controller.dfuController
        let snapshot = dfu.applePauseSnapshot

        return VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 8) {
                if snapshot.isActive {
                    UpdatesChrome.pill(
                        snapshot.pausedCount > 0
                            ? "Apple Device Manager blocked (\(snapshot.pausedCount))"
                            : "Apple Device Manager blocked",
                        color: DenPodTheme.roomSync)
                } else {
                    UpdatesChrome.pill("Apple Device Manager idle", color: DenPodTheme.muted)
                }

                UpdatesChrome.pill(dfuPhasePillText(dfu.phase), color: dfuPhasePillColor(dfu.phase))
                UpdatesChrome.pill("Dual-boot (--bl-inst)", color: store.accent.color)
                Spacer(minLength: 0)
            }

            VStack(alignment: .center, spacing: 16) {
                DFUMorphingStatusIcon(
                    state: dfuVisualState,
                    accent: store.accent.color,
                    size: 96
                )
                .animation(reduceMotion ? nil : .spring(response: 0.45, dampingFraction: 0.76),
                           value: dfuVisualState)

                dfuHeroContent(dfu.phase)
            }
            .padding(.vertical, 16)
            .frame(maxWidth: .infinity)
            .denPodBlockHairline()

            dfuImageRow

            UpdatesChrome.technicalDetails("Technical details") {
                if let manifestStatus = dfu.manifestStatus {
                    UpdatesChrome.monoLine(manifestStatus)
                }
                if !snapshot.pausedProcessNames.isEmpty {
                    UpdatesChrome.monoLine(
                        "Paused Apple helpers: \(snapshot.pausedProcessNames.joined(separator: ", "))")
                }
                if let diagnostic = dfu.lastScanDiagnostic, !diagnostic.isEmpty {
                    UpdatesChrome.monoLine(diagnostic)
                }
                switch dfu.phase {
                case .succeeded(let result) where !result.transcript.isEmpty:
                    UpdatesChrome.monoLine(result.transcript)
                case .failed(let failure) where !failure.detail.isEmpty:
                    UpdatesChrome.monoLine(failure.detail)
                case .scanning, .detected, .flashing, .succeeded, .failed:
                    EmptyView()
                }
            }

            dfuFooter
        }
    }

    @ViewBuilder
    private func dfuHeroContent(_ phase: DFUUpdateWizardPhase) -> some View {
        switch phase {
        case .scanning:
            if controller.dfuController.bootloaderImage == nil
                || controller.dfuController.manifestRefused {
                heroHeader(
                    "Choose a valid bootloader image",
                    controller.dfuController.manifestStatus
                        ?? "The DFU loop scanner starts automatically once a valid .ipod bootloader image is selected."
                )
            } else {
                VStack(spacing: 12) {
                    Text("Put your iPod into DFU mode")
                        .font(DenPodTheme.headingFont)
                        .foregroundStyle(DenPodTheme.ink)

                    HStack(spacing: 8) {
                        keycap("Menu")
                        Text("+")
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                        keycap("Select (Centre)")
                    }

                    Text("Keep the cable plugged in and hold Menu + Select together for about 12 seconds until the screen stays dark. DFU detection flashes the bootloader automatically using --bl-inst.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .multilineTextAlignment(.center)
                        .fixedSize(horizontal: false, vertical: true)

                    if controller.dfuController.isBusyAccessingUSB {
                        UpdatesChrome.helperText("DFU device spotted on USB — pausing Apple helpers and claiming access…")
                    }
                }
            }

        case .detected(let device):
            VStack(spacing: 12) {
                heroHeader(
                    "iPod detected in DFU mode!",
                    "You can release Menu + Select. Starting dual-boot bootloader install…"
                )
                UpdatesChrome.pill(
                    "\(device.modelName) · \(device.usbIdentifierText) · \(device.mode)",
                    color: DenPodTheme.roomSync)
            }

        case .flashing(let device):
            heroHeader(
                "Installing bootloader…",
                "Flashing \(controller.dfuController.bootloaderImage?.lastPathComponent ?? "bootloader") via --bl-inst to \(device.modelName). Do not unplug."
            )

        case .succeeded(let result):
            VStack(spacing: 10) {
                heroHeader(
                    "Bootloader installed!",
                    "Verified DFU install on \(result.device.modelName). Wrapping up…"
                )
            }

        case .failed(let failure):
            heroHeader("Bootloader installation failed", failure.message)
        }
    }

    private func heroHeader(_ title: String, _ body: String) -> some View {
        VStack(spacing: 6) {
            Text(title)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)
                .multilineTextAlignment(.center)
            Text(body)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .multilineTextAlignment(.center)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private var dfuImageRow: some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text("Bootloader")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 84, alignment: .leading)

            Text(controller.dfuController.bootloaderImage?.lastPathComponent ?? "None selected")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)
                .truncationMode(.middle)

            Spacer(minLength: 8)

            Button(controller.dfuController.bootloaderImage == nil
                   ? "Choose Image…"
                   : "Choose Another…") {
                chooseBootloaderImage()
            }
            .buttonStyle(.glass)
            .disabled(!controller.dfuController.canChangeImage)
        }
    }

    private var dfuFooter: some View {
        HStack {
            if case .failed = controller.dfuController.phase {
                Button("Back") {
                    controller.backToSetup()
                }
                .buttonStyle(.glass)

                Spacer()

                Button("Try Again") {
                    controller.retry()
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .keyboardShortcut(.defaultAction)
            } else {
                Button("Back") {
                    controller.backToSetup()
                }
                .buttonStyle(.glass)
                .disabled(!controller.canDismiss)

                Button("Cancel") {
                    onCancel()
                }
                .buttonStyle(.glass)
                .disabled(!controller.canDismiss)

                Spacer()

                UpdatesChrome.helperText("Apple Device Manager resumes automatically when finished.")
            }
        }
    }

    private func dfuPhasePillText(_ phase: DFUUpdateWizardPhase) -> String {
        switch phase {
        case .scanning(let attempt):
            return attempt > 0 ? "DFU scanner active · #\(attempt)" : "DFU scanner ready"
        case .detected:
            return "DFU detected"
        case .flashing:
            return "Flashing --bl-inst…"
        case .succeeded:
            return "Bootloader installed"
        case .failed:
            return "DFU failed"
        }
    }

    private func dfuPhasePillColor(_ phase: DFUUpdateWizardPhase) -> Color {
        switch phase {
        case .scanning: return store.accent.color
        case .detected, .flashing, .succeeded: return DenPodTheme.roomSync
        case .failed: return DenPodTheme.roomEmpty
        }
    }

    private func chooseBootloaderImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose Bootloader Image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = UpdatesChrome.imageContentTypes(
            forExtensions: ["ipod", "dfu", "bin", "img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        controller.dfuController.selectImage(
            url,
            bundledManifest: store.bundledManifest,
            activeManifest: store.activeManifest)
    }

    private func keycap(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.metaFont.weight(.semibold))
            .foregroundStyle(DenPodTheme.ink)
            .padding(.horizontal, 10)
            .padding(.vertical, 5)
            .overlay {
                Rectangle()
                    .stroke(DenPodTheme.hairline, lineWidth: 1)
            }
    }
}
