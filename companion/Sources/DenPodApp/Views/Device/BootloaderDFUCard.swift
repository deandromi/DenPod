// DenPod companion — Card 2: Bootloader DFU.
//
// Flashing works directly whenever a DFU/Recovery device is on the USB
// bus and an image is chosen — no mounted volume, board id or update
// decision is involved, because DFU has none of those. The steps list is
// the one shared guide, also exported as `UpdatesAndRepairView.dfuSteps`
// for the install wizard.

import AppKit
import Foundation
import SwiftUI
import DenPodCompanion

struct BootloaderDFUCard: View {
    @Environment(CompanionStore.self) private var store

    /// The shared DFU guide. `UpdatesAndRepairView.dfuSteps` forwards here,
    /// so the wizard and this card can never drift apart.
    static let dfuSteps: [String] = [
        "Connect the device with the cable.",
        "Quit anything that might claim it: Finder, Music, Apple Configurator.",
        "Hold Menu + Centre for ~12 seconds until the screen stays dark.",
        "Put the device into DFU. Its screen stays dark; that is correct.",
        "Wait until this window sees the DFU device.",
        "Keep the cable connected until the bootloader flash finishes. Do not unplug.",
    ]

    @State private var bootloaderImage: URL?
    @State private var bundledArtifacts: BundledReleaseArtifacts?
    @State private var hasLoadedBundled = false
    @State private var isFlashing = false
    @State private var flashResult: String?
    @State private var flashResultIsError = false
    @State private var flashed = false

    var body: some View {
        UpdatesChrome.settingsGroup("Bootloader DFU") {
            statusPills
            stepsList
            imageRow
            flashRow

            if let flashResult {
                Text(flashResult)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(flashResultIsError
                                     ? DenPodTheme.roomEmpty
                                     : DenPodTheme.roomSync)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .task { await refreshBundled() }
        .onChange(of: store.monitor.attachedDevice?.isDFU) { _, _ in
            flashResult = nil
            flashed = false
        }
    }

    private var statusPills: some View {
        VStack(alignment: .leading, spacing: 8) {
            if let attached = store.monitor.attachedDevice, attached.isDFU {
                UpdatesChrome.pill(
                    "DFU / Recovery detected · Apple \(String(format: "0x%04X:0x%04X", attached.vendorID, attached.productID)) · \(attached.name)",
                    color: DenPodTheme.roomError)
            } else {
                UpdatesChrome.pill("Not in DFU mode", color: DenPodTheme.muted)
            }

            if hasLoadedBundled {
                if bundledArtifacts?.mks5lbootURL != nil {
                    UpdatesChrome.pill("DFU flashing tool ready", color: DenPodTheme.roomSync)
                } else {
                    UpdatesChrome.pill("DFU flashing tool missing from this build", color: DenPodTheme.roomEmpty)
                }
            }
        }
    }

    private var stepsList: some View {
        VStack(alignment: .leading, spacing: 5) {
            ForEach(Array(Self.dfuSteps.enumerated()), id: \.offset) { index, step in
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
    }

    private var imageRow: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(bootloaderImage == nil
                       ? "Choose Image…"
                       : "Choose Another Image…") {
                    chooseBootloaderImage()
                }
                .buttonStyle(.glass)
                .disabled(isFlashing || flashed)
                .help("Choose a bootloader image (.ipod, .dfu, .bin or .img).")

                if let bootloaderImage {
                    Text(bootloaderImage.lastPathComponent)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }

            if bootloaderImage == nil {
                UpdatesChrome.helperText("Choose the bootloader image before flashing.")
            }
        }
    }

    private var flashRow: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(flashed ? "Bootloader Flashed" : "Flash Bootloader via DFU") {
                    Task { await flashBootloader() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(!canFlash || isFlashing || flashed)
                .help(flashHelp)

                if isFlashing {
                    ProgressView().controlSize(.small)
                    Text("Flashing…")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            UpdatesChrome.helperText(flashHelperText)
        }
    }

    private var canFlash: Bool {
        store.monitor.attachedDevice?.isDFU == true && bootloaderImage != nil
    }

    private var flashHelp: String {
        if store.monitor.attachedDevice?.isDFU != true {
            return "The device must be in DFU/Recovery first — its screen stays dark in DFU."
        }
        if bootloaderImage == nil {
            return "Choose the bootloader image first."
        }
        return "Flash the chosen bootloader to the DFU device."
    }

    private var flashHelperText: String {
        if store.monitor.connectedDevice != nil {
            return "A mounted volume is present, so the device is not in DFU. Put it into DFU first."
        }
        if store.monitor.attachedDevice?.isDFU != true {
            return "Put the DenPod into DFU (hold Menu + Centre until the screen stays dark), then flash."
        }
        if bootloaderImage == nil {
            return "DFU detected — choose the bootloader image to flash it."
        }
        return "DFU detected. Keep the cable connected until the flash finishes."
    }

    private func refreshBundled() async {
        let discovered = await Task.detached(priority: .utility) {
            BundledReleaseArtifacts.discover()
        }.value
        bundledArtifacts = discovered
        hasLoadedBundled = true
        if bootloaderImage == nil {
            bootloaderImage = discovered.bootloaderURL
        }
    }

    private func chooseBootloaderImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the bootloader image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = UpdatesChrome.imageContentTypes(
            forExtensions: ["ipod", "dfu", "bin", "img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        bootloaderImage = url
        flashed = false
        flashResult = nil
    }

    private func flashBootloader() async {
        guard store.monitor.attachedDevice?.isDFU == true else {
            flashResult = "No DFU/Recovery device is detected, so no flash was attempted. Hold Menu + Centre for ~12 seconds until the screen stays dark."
            flashResultIsError = true
            return
        }
        guard store.monitor.connectedDevice == nil else {
            flashResult = "A volume is mounted, so the device is not in DFU. No flash was attempted."
            flashResultIsError = true
            return
        }
        guard let image = bootloaderImage else {
            flashResult = "Choose the bootloader image before flashing."
            flashResultIsError = true
            return
        }

        if let refusal = verifyBootloader(image) {
            flashResult = refusal
            flashResultIsError = true
            return
        }

        isFlashing = true
        defer { isFlashing = false }

        let outcome = await DenPodHelperRunner.run(["dfu-flash", image.path])
        if outcome.ok {
            flashed = true
            flashResult = "Bootloader flashed. The device leaves DFU on its own — keep the cable connected while it restarts."
            flashResultIsError = false
        } else {
            flashResult = outcome.displayText
            flashResultIsError = true
        }
    }

    /// Verify the image against the bundled manifest first, so feed drift
    /// never blocks the bundled bootloader; a custom image falls back to
    /// the active manifest. No manifest at all means nothing to check
    /// against — the helper's own validation still applies.
    private func verifyBootloader(_ url: URL) -> String? {
        let isBundled = url == bundledArtifacts?.bootloaderURL
        guard let manifest = FirmwareVerification.preferredManifest(
            bundled: store.bundledManifest,
            active: store.activeManifest,
            isBundledFile: isBundled) else { return nil }
        let expectedHash = manifest.imageSHA256(for: .bootloader)
        let expectedLength = manifest.imageLength(for: .bootloader)
        if expectedHash.hex == String(repeating: "0", count: 64) || expectedLength == 0 {
            return nil
        }
        do {
            switch try manifest.checkDownload(at: url, for: .bootloader) {
            case .verified:
                return nil
            case let .refused(refusal):
                switch refusal {
                case let .length(_, expected, actual):
                    return "Refused bootloader image: expected \(expected) bytes, found \(actual) bytes."
                case let .digest(_, expected, actual):
                    return "Refused bootloader image: its hash (\(actual.hex.prefix(12))…) does not match this release (\(expected.hex.prefix(12))…)."
                }
            }
        } catch {
            return "The bootloader image could not be verified: \(error.localizedDescription)"
        }
    }
}
