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
    @State private var showingPreview = false

    var body: some View {
        let status = store.deviceStatus
        VStack(alignment: .leading, spacing: 12) {
            header(status: status)

            hairline

            if !store.isSyncing {
                Button {
                    showingPreview.toggle()
                } label: {
                    HStack(spacing: 8) {
                        Text("\(store.pendingCount) pending")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.ink)
                        if store.settingsAndPlaylistsDirty {
                            Text("· Settings pending")
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                        }
                        Spacer(minLength: 8)
                        Image(systemName: "chevron.right")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .help("Open the sync preview")
                .popover(isPresented: $showingPreview) {
                    SyncPreviewPopover(preview: store.syncPreview)
                }
            }

            if !store.pendingDeviceRemovalPaths.isEmpty {
                HStack(spacing: 8) {
                    Text("\(store.pendingDeviceRemovalPaths.count) device \(store.pendingDeviceRemovalPaths.count == 1 ? "removal" : "removals") pending")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Spacer(minLength: 8)
                    Button("Cancel") {
                        store.cancelPendingDeviceRemovals()
                    }
                    .buttonStyle(.glass)
                    .controlSize(.small)
                }
            }

            if !store.lyricsWarnings.isEmpty {
                Text("Lyrics: \(store.lyricsWarnings.denPodSummary)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let statusMessage = store.statusMessage, !statusMessage.isEmpty {
                Text(statusMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            actions
        }
        .padding(14)
        .frame(width: 300, alignment: .leading)
    }

    private var hairline: some View {
        Rectangle()
            .fill(DenPodTheme.hairline)
            .frame(height: 1)
    }

    // MARK: - State

    private func header(status: DeviceStatusPresentation) -> some View {
        HStack(alignment: .center, spacing: 10) {
            Image(systemName: status.systemImage)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(status.color)
                .accessibilityHidden(true)

            VStack(alignment: .leading, spacing: 2) {
                Text(status.title)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Text(status.subtitle)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(2)
            }

            Spacer(minLength: 4)
        }
        .help(status.help)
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
            .disabled(!store.canStartLibrarySync)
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
                      || isEjecting || store.isSyncing || store.isSyncStarting || store.deviceWizardActive)
            .help("Eject the connected DenPod")

            hairline

            Button {
                NSApplication.shared.terminate(nil)
            } label: {
                Label("Quit DenPod", systemImage: "power")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .keyboardShortcut("q")
        }
        .buttonStyle(.glass)
        .controlSize(.small)
    }
}
