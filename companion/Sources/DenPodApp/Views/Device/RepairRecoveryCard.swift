// DenPod companion — Card 3: Repair & Recovery.
//
// The quiet card, like Bootloader DFU and First Install: one status
// pill, "Repair & Recovery Wizard…", and the automatic repair pipeline
// runs in the wizard (RepairWizardView) — this card only opens it. The
// compact Service Mode controls stay here-only-when-Service-Mode because
// standalone write unlock is also sync and firmware work; the E-08
// banner appears only while the device actually needs it.

import SwiftUI
import DenPodCompanion

struct RepairRecoveryCard: View {
    @Environment(CompanionStore.self) private var store

    var onOpenWizard: () -> Void = {}

    var body: some View {
        UpdatesChrome.settingsGroup("Repair & Recovery") {
            HStack(alignment: .center, spacing: 12) {
                statusPill

                Spacer(minLength: 12)

                Button("Repair & Recovery Wizard…") {
                    onOpenWizard()
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(store.isSyncing)
                .help(store.isSyncing
                      ? "Wait for the current sync to finish before opening the repair wizard."
                      : "Open the automatic repair wizard to check the journal, optionally create a verified backup, repair, and safely eject.")
            }

            UpdatesChrome.helperText("Opens an automatic repair wizard that claims the disk, checks the HFS+ journal read-only, lets you choose whether to create a verified raw backup first, repairs the volume, and safely ejects.")

            if store.isServiceMode {
                serviceModeControls
            }

            if showsE08Banner {
                e08Banner
            }
        }
    }

    private var statusPill: some View {
        Group {
            if showsE08Banner {
                UpdatesChrome.pill("E-08 — journal may be dirty",
                                   color: DenPodTheme.roomError)
            } else if store.isServiceMode {
                UpdatesChrome.pill(
                    store.serviceModeReadOnly
                        ? "Service Mode · Read-Only"
                        : "Service Mode · Write Unlocked",
                    color: store.serviceModeReadOnly
                        ? DenPodTheme.roomError
                        : DenPodTheme.roomSync)
            } else if store.monitor.connectedDevice != nil {
                UpdatesChrome.pill("Device connected", color: DenPodTheme.roomSync)
            } else {
                UpdatesChrome.pill("No device", color: DenPodTheme.muted)
            }
        }
    }

    // MARK: - Service Mode controls (Service Mode only)

    private var serviceModeControls: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .center, spacing: 12) {
                Image(systemName: store.serviceModeReadOnly
                      ? "lock.shield.fill" : "lock.open.fill")
                    .foregroundStyle(store.serviceModeReadOnly
                                     ? DenPodTheme.roomError
                                     : DenPodTheme.roomSync)

                VStack(alignment: .leading, spacing: 2) {
                    Text(serviceModeHeading)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                    if let statusError = store.serviceModeStatusError {
                        Text("Status unknown: \(statusError)")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.roomError)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }

                Spacer(minLength: 12)

                Button("Refresh") {
                    Task { @MainActor in
                        await store.refreshServiceModeStatus()
                    }
                }
                .buttonStyle(.glass)
                .help("Query the device over USB. This elevates once, on your action — it is not polled in the background.")

                if store.serviceModeReadOnly {
                    Button("Request Write Unlock") {
                        Task { @MainActor in
                            await store.requestServiceWriteUnlock()
                        }
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
                    .help("Ask the DenPod for write access. Hold Centre on the DenPod to confirm.")
                } else {
                    Button("Relock Read-Only") {
                        Task { @MainActor in
                            await store.relockServiceMode()
                        }
                    }
                    .buttonStyle(.glass)
                    .help("Return the DenPod to read-only Service Mode.")
                }
            }

            if store.serviceModeReadOnly {
                UpdatesChrome.helperText("To unlock: press Request Write Unlock, then hold Centre on the DenPod.")
            }
        }
    }

    private var serviceModeHeading: String {
        if store.serviceModeReadOnly {
            return store.serviceModeAwaitingConfirm
                ? "Read-only — hold Centre on the DenPod to confirm"
                : "Service Mode · Read-Only"
        }
        return "Service Mode · Write Unlocked"
    }

    // MARK: - E-08 banner

    private var showsE08Banner: Bool {
        if store.monitor.connectedDevice?.failureCode == "E-08" { return true }
        // Unmounted but present on the bus: the classic E-08 shape — the
        // journal is dirty and macOS will not mount the volume.
        return store.monitor.connectedDevice == nil
            && store.monitor.attachedDevice != nil
            && store.monitor.attachedDevice?.isDFU != true
    }

    private var e08Banner: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Image(systemName: "exclamationmark.triangle.fill")
                    .foregroundStyle(DenPodTheme.roomError)
                Text("The journal may be dirty and stopping the DenPod mounting (E-08). Open the repair wizard to check it read-only, optionally take the verified backup, then run the repair.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            UpdatesChrome.technicalDetails("How repair works") {
                Text("The helper unmounts the disk, runs the volume repair (which replays the journal), and if that refuses the unmounted volume falls back to a direct journal replay — never a journal delete or erase. It then unmounts cleanly and verifies read-only. Eject when done so the replayed journal stays replayed.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.leading, 12)
        .padding(.vertical, 8)
        .frame(maxWidth: .infinity, alignment: .leading)
        .overlay(alignment: .leading) {
            Rectangle()
                .fill(DenPodTheme.roomError)
                .frame(width: 3)
                .accessibilityHidden(true)
        }
        .denPodBlockHairline()
    }
}
