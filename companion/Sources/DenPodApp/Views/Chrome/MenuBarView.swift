// DenPod companion — the menu bar's small window onto the same connected state.
//
// The menu bar is a shortcut, not a second control surface: it asks the store
// the same questions the window does and calls the same actions. Sync only runs
// when the plan is loaded and fits, cancel is offered only while a sync is in
// flight, and Eject only appears when the connected device has a BSD disk.

import AppKit
import SwiftUI
import DenPodCompanion

struct MenuBarView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.openWindow) private var openWindow

    @State private var isEjecting = false

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            header

            Divider()

            if !store.pendingDeviceRemovalPaths.isEmpty {
                HStack(spacing: 8) {
                    Text("\(store.pendingDeviceRemovalPaths.count) device \(store.pendingDeviceRemovalPaths.count == 1 ? "removal" : "removals") pending")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Spacer(minLength: 8)
                    Button("Cancel") {
                        store.cancelPendingDeviceRemovals()
                    }
                    .buttonStyle(.link)
                    .controlSize(.small)
                }
            }

            if let status = store.statusMessage, !status.isEmpty {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            actions
        }
        .padding(14)
        .frame(width: 300, alignment: .leading)
    }

    // MARK: - State

    private var stateSymbol: String {
        if store.monitor.connectedDevice != nil { return "internaldrive" }
        if store.attachedButUnmounted != nil { return "externaldrive.badge.exclamationmark" }
        return "internaldrive"
    }

    private var stateColor: Color {
        if store.isSyncing { return DenPodTheme.roomSync }
        if store.overflowBytes != nil { return DenPodTheme.roomEmpty }
        if store.isServiceMode && store.serviceModeReadOnly { return DenPodTheme.roomError }
        if store.monitor.connectedDevice != nil { return DenPodTheme.roomSync }
        return DenPodTheme.muted
    }

    private var deviceTitle: String {
        store.monitor.connectedDevice?.name
            ?? store.attachedButUnmounted?.name
            ?? "No DenPod connected"
    }

    private var stateSubtitle: String {
        if let device = store.monitor.connectedDevice {
            if store.isServiceMode {
                return store.serviceModeReadOnly
                    ? "\(device.name) · Service Mode (Read-Only)"
                    : "\(device.name) · Service Mode (Write Unlocked)"
            }
            if !store.isSnapshotLoaded { return "Reading device…" }
            if store.isSyncing {
                let percent = Int((min(max(store.syncProgress, 0), 1) * 100).rounded())
                return "Syncing · \(percent)%"
            }
            if let overflow = store.overflowBytes {
                let bytes = ByteCountFormatter.string(
                    fromByteCount: Int64(clamping: overflow),
                    countStyle: .file)
                return "This is \(bytes) too much · \(store.pendingCount) pending"
            }
            return "Connected · \(store.pendingCount) pending"
        }
        if store.attachedButUnmounted != nil {
            return "Connected over USB · volume not mounted"
        }
        return "Connect via USB"
    }

    private var header: some View {
        HStack(alignment: .center, spacing: 10) {
            Image(systemName: stateSymbol)
                .font(.title3)
                .foregroundStyle(stateColor)
                .accessibilityHidden(true)

            VStack(alignment: .leading, spacing: 2) {
                Text(deviceTitle)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Text(stateSubtitle)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(2)
            }

            Spacer(minLength: 4)
        }
    }

    private var canStartSync: Bool {
        store.monitor.connectedDevice != nil
            && store.isSnapshotLoaded
            && !store.isSyncing
            && store.overflowBytes == nil
            && !(store.isServiceMode && store.serviceModeReadOnly)
            && (store.pendingCount > 0 || store.settingsAndPlaylistsDirty
                || !store.pendingDeviceRemovalPaths.isEmpty)
    }

    private var actions: some View {
        VStack(alignment: .leading, spacing: 6) {
            Button {
                Task { @MainActor in
                    await store.startSync()
                }
            } label: {
                Label(store.isSyncing ? "Syncing…" : "Sync Now",
                      systemImage: "arrow.down.circle")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .disabled(!canStartSync)
            .help("Sync the staged library to the connected DenPod")

            Button {
                store.cancelSync()
            } label: {
                Label(store.isCancellingSync ? "Cancelling…" : "Cancel Sync",
                      systemImage: "xmark.circle")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .disabled(!store.isSyncing || store.isCancellingSync)
            .help("Stop the current sync after the item in progress")

            Button {
                openWindow(id: "main")
                NSApplication.shared.activate(ignoringOtherApps: true)
            } label: {
                Label("Open DenPod Window", systemImage: "macwindow")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }

            Button {
                Task { @MainActor in
                    guard !isEjecting else { return }
                    isEjecting = true
                    defer { isEjecting = false }
                    _ = await store.ejectConnectedDevice()
                }
            } label: {
                Label(isEjecting ? "Ejecting…" : "Eject",
                      systemImage: "eject")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .disabled(store.monitor.connectedDevice?.bsdDisk == nil
                      || isEjecting || store.isSyncing)
            .help("Eject the connected DenPod")

            Divider()

            Button {
                NSApplication.shared.terminate(nil)
            } label: {
                Label("Quit DenPod", systemImage: "power")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .keyboardShortcut("q")
        }
        .buttonStyle(.bordered)
        .controlSize(.regular)
    }
}
