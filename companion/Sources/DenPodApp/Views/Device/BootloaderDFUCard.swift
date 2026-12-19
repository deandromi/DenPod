// DenPod companion — Card 2: Bootloader DFU.
//
// The quiet card: one status pill, "DFU Update Wizard…", and the bundled
// image when there is one. The wizard itself (DFUUpdateWizardView) pauses
// Apple Device Manager, runs the continuous DFU loop scanner while the
// person holds Menu + Select, and flashes the bootloader automatically —
// this card only opens it. The steps list below stays the one shared
// guide, also exported as `UpdatesAndRepairView.dfuSteps` for the install
// wizard.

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

    var onOpenWizard: () -> Void = {}

    @State private var bundledArtifacts: BundledReleaseArtifacts?
    @State private var hasLoadedBundled = false

    private var updateAllowed: Bool {
        guard let release = store.bundledManifest, release.offersBootloader,
              let device = store.monitor.connectedDevice, !device.isServiceMode,
              bundledArtifacts?.bootloaderURL != nil else { return false }
        return device.version == release.firmware.version && release.bootloader.version > device.bootloaderVersion
    }

    var body: some View {
        UpdatesChrome.settingsGroup("Bootloader DFU") {
            HStack(alignment: .center, spacing: 12) {
                statusPill

                Spacer(minLength: 12)

                Button("DFU Update Wizard…") {
                    onOpenWizard()
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(store.isSyncing || !updateAllowed)
                .help(store.isSyncing
                      ? "Wait for the current sync to finish before starting DFU."
                      : "Open the guided DFU wizard to pause Apple Device Manager, scan for DFU, and flash the bootloader.")
            }

            UpdatesChrome.helperText(updateAllowed
                ? "The verified bootloader flashes automatically when DFU is detected."
                : "A bootloader update requires a newer hardware-tested image and a connected iPod already running this release’s firmware. For a firmware update, use the firmware card.")

            if let url = bundledArtifacts?.bootloaderURL {
                UpdatesChrome.infoRow("Bundled image", url.lastPathComponent)
            }
        }
        .task { await refreshBundled() }
    }

    private var statusPill: some View {
        Group {
            if let attached = store.monitor.attachedDevice, attached.isDFU {
                UpdatesChrome.pill(
                    "DFU / Recovery detected · Apple \(String(format: "0x%04X:0x%04X", attached.vendorID, attached.productID))",
                    color: DenPodTheme.roomError)
            } else if hasLoadedBundled && bundledArtifacts?.mks5lbootURL != nil {
                UpdatesChrome.pill("DFU flashing tool ready", color: DenPodTheme.roomSync)
            } else if hasLoadedBundled {
                UpdatesChrome.pill("DFU flashing tool missing from this build", color: DenPodTheme.roomEmpty)
            } else {
                UpdatesChrome.pill("Checking DFU tools…", color: DenPodTheme.muted)
            }
        }
    }

    private func refreshBundled() async {
        let discovered = await Task.detached(priority: .utility) {
            BundledReleaseArtifacts.discover()
        }.value
        bundledArtifacts = discovered
        hasLoadedBundled = true
    }
}
