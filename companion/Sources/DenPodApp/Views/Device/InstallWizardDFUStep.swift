// DenPod companion — InstallWizardView DFU step.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

extension InstallWizardView {
    // MARK: - DFU

    var dfuContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("DFU")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("To flash a bootloader the device must be in DFU — and DFU and a mounted music volume are mutually exclusive states of the same device. This step says which one it can actually see:")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if let dfu = attachedDFUDevice {
                infoLine("USB device", "\(dfu.name) · Apple 0x05AC:0x\(String(format: "%04X", dfu.productID))")
                Text("A DFU/Recovery device is detected on the USB bus. No volume is mounted in DFU; that is expected, not a missing device.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            } else if store.monitor.connectedDevice != nil {
                Text("A mounted music volume is present, so the device is not in DFU right now. Put it into DFU (screen stays dark) for a bootloader flash, or skip the flash below if the bootloader is already installed — the firmware step then runs against the mounted disk.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                Text("No DFU device is detected on the USB bus yet.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            VStack(alignment: .leading, spacing: 5) {
                ForEach(Array(UpdatesAndRepairView.dfuSteps.enumerated()), id: \.offset) { index, step in
                    HStack(alignment: .firstTextBaseline, spacing: 10) {
                        Text("\(index + 1).")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .frame(width: 18, alignment: .trailing)
                        Text(step)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(bootloaderImage == nil
                       ? "Choose Bootloader Image…"
                       : "Choose Another Image…") {
                    chooseBootloaderImage()
                }
                .buttonStyle(.glass)
                .disabled(isWorking)

                if let bootloaderImage {
                    Text(bootloaderImage.lastPathComponent)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }

            if let bootloaderManifestStatus {
                Text(bootloaderManifestStatus)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(bootloaderManifestRefused ? DenPodTheme.ink : DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Flash Bootloader via DFU") {
                    Task { await flashBootloaderViaDFU() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(attachedDFUDevice == nil || bootloaderImage == nil
                          || bootloaderManifestRefused || isWorking)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if attachedDFUDevice == nil {
                Text("The DFU flash runs only against a device the USB bus reports in DFU/Recovery. A mounted volume is never claimed to be in DFU.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else if bootloaderManifestRefused {
                Text("The chosen bootloader does not match the release manifest above, so the DFU flash is refused until a matching image is chosen.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let dfuFlashResultText {
                Text(dfuFlashResultText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Toggle("Bootloader already installed — skip the DFU flash (firmware only). No DFU flash is performed; the device stays in its normal mounted state for the firmware step.",
                   isOn: $skipBootloaderFlash)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)
                .onChange(of: skipBootloaderFlash) { _, skipped in
                    if skipped {
                        dfuConfirmed = true
                        _ = model.recordDFUConfirmed(true)
                    } else if !dfuFlashCompleted {
                        // Withdrawing the skip withdraws its confirmation,
                        // unless a DFU flash actually completed — that
                        // stands on its own result, not on the checkbox.
                        dfuConfirmed = false
                        _ = model.recordDFUConfirmed(false)
                    }
                }

            Toggle("The device is in DFU mode (its screen stays dark) and the cable is connected. Keep it connected until the flash finishes — do not unplug.",
                   isOn: $dfuConfirmed)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)
                .onChange(of: dfuConfirmed) { _, confirmed in
                    _ = model.recordDFUConfirmed(confirmed)
                }
        }
        .onAppear {
            // Pre-select the bundled bootloader on arrival (never
            // overwriting a person's choice) and hold it to the manifest.
            if bootloaderImage == nil {
                bootloaderImage = BundledReleaseArtifacts.discover().bootloaderURL
            }
            if bootloaderImage != nil {
                Task { await verifyBootloaderSelection() }
            }
        }
    }

    private func chooseBootloaderImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the bootloader image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        // `.ipod` has no declared UTI; the generic data type keeps it
        // selectable (the helper's extension check remains the refusal).
        var types = ["ipod", "dfu", "bin", "img"].compactMap {
            UTType(filenameExtension: $0)
        }
        if types.count < 4 { types.append(.data) }
        panel.allowedContentTypes = types
        guard panel.runModal() == .OK, let url = panel.url else { return }
        bootloaderImage = url
        dfuFlashResultText = nil
        // A new image is a new flash: any completion recorded against the
        // old one no longer stands, and neither does its confirmation
        // (unless the skip is what confirms DFU).
        dfuFlashCompleted = false
        if !skipBootloaderFlash {
            dfuConfirmed = false
            _ = model.recordDFUConfirmed(false)
        }
        Task { await verifyBootloaderSelection() }
    }

    private func flashBootloaderViaDFU() async {
        guard let dfu = attachedDFUDevice else {
            dfuFlashResultText = "No DFU/Recovery device is detected on the USB bus, so no bootloader flash was attempted."
            return
        }
        guard let image = bootloaderImage else {
            dfuFlashResultText = "Choose the bootloader image before flashing."
            return
        }
        await verifyBootloaderSelection()
        guard !bootloaderManifestRefused else {
            dfuFlashResultText = bootloaderManifestStatus
                ?? "The bootloader does not match the release manifest, so no DFU flash was attempted."
            return
        }

        isWorking = true
        errorText = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["dfu-flash", image.path])
        if outcome.ok {
            dfuFlashResultText = "Bootloader flashed to \(dfu.name) (Apple 0x05AC:0x\(String(format: "%04X", dfu.productID))) from \(image.lastPathComponent). The device is no longer in DFU for the firmware step that follows."
            dfuFlashCompleted = true
            dfuConfirmed = true
            _ = model.recordDFUConfirmed(true)
        } else {
            dfuFlashResultText = outcome.displayText
        }
    }
}
