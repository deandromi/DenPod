// DenPod companion — §7.8's updates, §8.7's repair, and §8.8's one format.
//
// Four cards in the app's Liquid Glass language (see DeviceSettingsView):
// Firmware Update, Bootloader DFU, Repair & Recovery, and First Install —
// each in its own file under Views/Device/, drawn by the shared chrome in
// UpdatesChrome. This root view owns only the page frame, the device read
// the first-install gate needs, and the wizard presentation.
//
// The privileged commands go through §7.9's helper executable, which owns
// the fixed allowlist. No view here builds a shell string: each passes an
// argv array to `DenPodHelper` and reads the one JSON object it prints.

import Foundation
import SwiftUI
import DenPodCompanion

public struct UpdatesAndRepairView: View {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @Environment(CompanionStore.self) private var store

    @State private var hasReadDevice = false
    @State private var isReadingDevice = false
    @State private var showingDFUWizard = false

    public init() {}

    /// The shared DFU guide, forwarded from BootloaderDFUCard so the
    /// install wizard and the DFU card show the same steps. Internal:
    /// InstallWizardView reads this at its DFU step.
    static let dfuSteps: [String] = BootloaderDFUCard.dfuSteps

    /// Firmware-part verification, forwarded to `FirmwareVerification`.
    /// Internal static: InstallWizardView and the suites call this exact
    /// hook before any sector is written.
    internal static func verifyFirmwarePart(at partURL: URL,
                                            against manifest: UpdateManifest) -> String? {
        FirmwareVerification.verifyFirmwarePart(at: partURL, against: manifest)
    }

    public var body: some View {
        ScrollViewReader { proxy in
            ScrollView {
                VStack(alignment: .leading, spacing: 20) {
                    header

                    DeviceConnectionBanner { target in
                        withAnimation(reduceMotion ? nil : .easeInOut(duration: 0.24)) {
                            proxy.scrollTo(target, anchor: .top)
                        }
                    }

                    DeviceUpdateCard(isReadingDevice: isReadingDevice)
                        .id("update")

                    BootloaderDFUCard {
                        showingDFUWizard = true
                    }
                    .id("dfu")

                    RepairRecoveryCard {
                        store.isShowingRepair = true
                    }
                    .disabled(store.isSyncing || store.isSyncStarting)
                    .id("repair")

                    FirstInstallCard(hasReadDevice: hasReadDevice,
                                     isReadingDevice: isReadingDevice) {
                        store.presentFirstInstall()
                    }
                    .disabled(store.isSyncing || store.isSyncStarting)
                }
                .frame(maxWidth: 860, alignment: .leading)
                .padding(.horizontal, 32)
                .padding(.vertical, 28)
                .frame(maxWidth: .infinity, alignment: .center)
            }
        }
        .background(DenPodTheme.canvas)
        .task(id: store.monitor.connectedDevice?.id ?? store.monitor.attachedDevice?.name) {
            await readDevice()
        }
        .onChange(of: store.isSyncing) { _, isSyncing in
            if isSyncing {
                hasReadDevice = false
            } else {
                Task { await readDevice() }
            }
        }
        .sheet(isPresented: $showingDFUWizard) {
            DFUUpdateWizardView(monitor: store.monitor)
        }
        .sheet(isPresented: Binding(get: { store.isShowingRepair }, set: { store.isShowingRepair = $0 })) {
            RepairWizardView(monitor: store.monitor, store: store)
        }
    }

    /// The page needs the store's snapshot read before the first-install
    /// gate can believe "empty". A volume that has not been read is not
    /// evidence, so the gate stays closed until this returns.
    private func readDevice() async {
        store.monitor.startMonitoring()
        let id = store.monitor.connectedDevice?.id
        isReadingDevice = true
        await store.refreshFromDevice()
        guard !Task.isCancelled,
              store.monitor.connectedDevice?.id == id else { return }
        hasReadDevice = store.monitor.connectedDevice != nil && !store.isSyncing
        isReadingDevice = false
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Device")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("Updates & Repair")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Update the firmware, flash a bootloader over DFU, repair a journal, or prepare a brand-new device — each in its own card, each gated before anything is written.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let status = store.statusMessage, !status.isEmpty {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(store.accent.color)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.top, 2)
            }
        }
        .padding(.bottom, 4)
    }
}
