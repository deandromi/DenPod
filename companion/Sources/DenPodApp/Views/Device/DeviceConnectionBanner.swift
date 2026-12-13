// DenPod companion — the live connection banner at the top of Updates & Repair.
//
// A small Vinyl Room beside a glass status pill that mirrors the toolbar
// pill in ContentView, plus one contextual quick action that scrolls to
// the card that owns the state the pill is reporting.

import SwiftUI

struct DeviceConnectionBanner: View {
    @Environment(CompanionStore.self) private var store

    /// Scroll target ids: "update", "dfu" or "repair".
    var onQuickAction: (String) -> Void = { _ in }

    var body: some View {
        HStack(alignment: .center, spacing: 16) {
            VinylRoomView(state: roomState, accent: store.accent, size: 56)

            GlassEffectContainer(spacing: 8) {
                HStack(spacing: 6) {
                    Circle()
                        .fill(status.color)
                        .frame(width: 7, height: 7)
                    Text(status.text)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineLimit(1)
                }
                .padding(.horizontal, 12)
                .padding(.vertical, 6)
                .glassEffect(.regular.interactive(), in: Capsule())
            }
            .help(status.help)
            .accessibilityElement(children: .combine)
            .accessibilityLabel(status.help)

            Spacer(minLength: 12)

            if let quick = status.quick {
                Button(quick.title) {
                    onQuickAction(quick.target)
                }
                .buttonStyle(.glass)
                .help(quick.help)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private struct Status {
        let text: String
        let color: Color
        let help: String
        let quick: (title: String, target: String, help: String)?
    }

    private var status: Status {
        if let device = store.monitor.connectedDevice {
            if store.isServiceMode {
                let readOnly = store.serviceModeReadOnly
                return Status(
                    text: "\(device.name) · Service Mode \(readOnly ? "· Read-Only" : "· Write Unlocked")",
                    color: readOnly ? DenPodTheme.roomError : DenPodTheme.roomSync,
                    help: readOnly
                        ? "Service Mode is read-only. Request a write unlock in Repair below — hold Centre on the DenPod to confirm."
                        : "Service Mode write access is unlocked for this session.",
                    quick: ("Open Repair", "repair",
                            "Go to the Repair card."))
            }
            return Status(
                text: "\(device.name) · Mounted · Sync Mode",
                color: DenPodTheme.roomSync,
                help: "Connected in Sync Mode. Firmware updates stage over this cable with no administrator password.",
                quick: ("Update Firmware", "update",
                        "Go to the Firmware Update card."))
        }

        if let attached = store.monitor.attachedDevice {
            if attached.isDFU {
                return Status(
                    text: "\(attached.name) · DFU / Recovery",
                    color: DenPodTheme.roomError,
                    help: "In DFU/Recovery no volume mounts — that is expected. Flash the bootloader from the Bootloader DFU card.",
                    quick: ("Open Bootloader DFU", "dfu",
                            "Go to the Bootloader DFU card."))
            }
            if attached.isServiceMode {
                return Status(
                    text: "\(attached.name) · Service Mode \(store.serviceModeReadOnly ? "· Read-Only" : "· Write Unlocked")",
                    color: store.serviceModeReadOnly ? DenPodTheme.roomError : DenPodTheme.roomSync,
                    help: "Service Mode over USB, volume not mounted. Repair and firmware install work on the whole disk from here.",
                    quick: ("Open Repair", "repair",
                            "Go to the Repair card."))
            }
            return Status(
                text: "\(attached.name) · USB Connected (Not Mounted)",
                color: DenPodTheme.muted,
                help: "Connected over USB, but its music volume is not mounted.",
                quick: ("Open Repair", "repair",
                        "Go to the Repair card."))
        }

        return Status(
            text: "No Device",
            color: DenPodTheme.muted,
            help: "No DenPod is connected. Connect one with a cable.",
            quick: nil)
    }

    private var roomState: VinylRoomState {
        if store.monitor.attachedDevice?.isDFU == true { return .error }
        return store.roomState
    }
}
